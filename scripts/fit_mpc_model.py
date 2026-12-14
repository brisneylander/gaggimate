"""Fit a boiler model for model-predictive control to logged Silvia runs (tools/silvia-data), in two layouts:

  fusion    mdwasp's BrewMpcModel: the heater in the water (element counted with it), the sensor on the boiler wall
            behind a first-order probe lag, the group head coupled to the water (or the wall, --head-on-body), the
            standing loss from the wall. Capacities from the Fusion model; conductances, probe lag, heater dead time
            fitted.
  lasimona  the simulator's plant (test_heat_balance_predictor.cpp): heater into an element/wall node, water, group
            head; the sensor sees the water through a transport delay and a first-order lag; the loss from the group
            head.

Each run is replayed open loop: the logged heater output (hp, %) and pump flow (fl, ml/s, drawing water at the inlet
temperature from the water node) drive the model, which is compared with the logged reading (ct + the temperature
offset in force, runs.json). Runs that start from Standby begin with every node at the reading; warm runs begin at the
model's own steady state holding the reading.

usage: python -I scripts/fit_mpc_model.py [--head-on-body] [--free-capacities]     (needs numpy, scipy; numba speeds it up)
"""
import csv
import json
import math
import os
import sys

import numpy as np
from scipy.optimize import minimize

try:
    from numba import njit
except ImportError:  # plain Python: same results, much slower
    def njit(*a, **k):
        return (lambda f: f) if not a or not callable(a[0]) else a[0]

DATA = os.path.join(os.path.dirname(__file__), "..", "tools", "silvia-data")
DT = 0.25
HEATER_W = 1100.0
AMBIENT = 22.0
WATER_J_PER_ML_K = 4.18
FIT = ["coldstart-2026-12-10-boost12", "coldstart-2026-12-11-boost8", "coldstart-2026-12-13-warmup-fixes",
       "coldstart-2026-12-09-boost5", "warmup-2026-11-02-0645"]
CHECK = ["pidcal-2026-12-08-1-lasimona-kf07", "pidcal-2026-12-08-2-stock", "pidcal-2026-12-08-3-set-a",
         "pidcal-2026-12-08-4-set-b", "pidcal-2026-12-08-5-lasimona-kf10", "pidcal-2026-12-08-hold20"]  # not warmup-2026-11-02-0809: it steams (above 100 °C, not modelled)
# Fusion capacities (J/K) from mdwasp's BrewMpcModel for the Silvia, and its seeds.
FUSION = dict(Cb=448.0, Cw=1375.0, Ch=600.0, kwb=40.0, kh=20.0, kloss=2.0, lag=5.0, dead=2.0, tin=18.0)
# The committed WARMUP_PLANT (test_heat_balance_predictor.cpp) and its sensor (simulateHeatUp()).
LASIMONA = dict(Ce=215.8, Cw=1213.9, Ch=1342.8, kew=9.2, kh=4.3, kloss=47.0 / 76.0, delay=4.6, lag=15.0, tin=30.0)


def load(name):
    meta = {m["file"]: m for m in json.load(open(os.path.join(DATA, "runs.json")))}[name + ".csv"]
    offset = float(meta["settings"]["temperatureOffset"])
    rows = [r for r in csv.DictReader(open(os.path.join(DATA, name + ".csv"))) if r["ct"] and not r["event"]]
    if name.startswith("warmup"):
        t_start = next(int(r["unix_ms"]) for r in rows if float(r["hp"] or 0) > 50)  # from the wake-up
        t_start -= 30000
    else:
        t_start = next(int(r["unix_ms"]) for r in rows if r["active"] == "1")
        t_start -= 30000
    t_end = max(int(r["unix_ms"]) for r in rows if r["active"] == "1") + 60000 if any(r["active"] == "1" for r in rows) \
        else t_start + 1500000
    rows = [r for r in rows if t_start <= int(r["unix_ms"]) <= t_end]
    t = np.array([(int(r["unix_ms"]) - t_start) / 1000.0 for r in rows])
    ct = np.array([float(r["ct"]) + offset for r in rows])
    hp = np.array([float(r["hp"] or 0) / 100.0 for r in rows])
    fl = np.array([max(float(r["fl"] or 0), 0.0) for r in rows])
    n = int(t[-1] / DT) + 1
    idx = np.clip(np.searchsorted(t, np.arange(n) * DT, side="right") - 1, 0, len(t) - 1)
    return dict(name=name, t=t, ct=ct, power=HEATER_W * hp[idx], flow=fl[idx], cold=ct[0] < 60.0)


@njit(cache=True)
def sim_fusion(power, flow, cb, cw, ch, kwb, kh, kloss, lag, dead, tin, amb, head_on_body, w0, b0, h0, p0):
    n = len(power)
    out = np.empty(n)
    d = max(int(dead / 0.25), 0)
    w, b, h, p = w0, b0, h0, p0
    for i in range(n):
        q = power[i - d] if i >= d else 0.0
        draw = flow[i] * 4.18 * (w - tin)
        wb = kwb * (w - b)
        if head_on_body:
            hh = kh * (b - h)
            w += (q - wb - draw) * 0.25 / cw
            b += (wb - hh - kloss * (b - amb)) * 0.25 / cb
        else:
            hh = kh * (w - h)
            w += (q - wb - hh - draw) * 0.25 / cw
            b += (wb - kloss * (b - amb)) * 0.25 / cb
        h += hh * 0.25 / ch
        p += (b - p) * 0.25 / lag
        out[i] = p
    return out


@njit(cache=True)
def sim_lasimona(power, flow, ce, cw, ch, kew, kh, kloss, delay, lag, tin, amb, e0, w0, h0, p0):
    n = len(power)
    out = np.empty(n)
    d = max(int(delay / 0.25), 1)
    pipe = np.full(d, w0)
    e, w, h, p = e0, w0, h0, p0
    for i in range(n):
        ew = kew * (e - w)
        wh = kh * (w - h)
        draw = flow[i] * 4.18 * (w - tin)
        e += (power[i] - ew) * 0.25 / ce
        w += (ew - wh - draw) * 0.25 / cw
        h += (wh - kloss * (h - amb)) * 0.25 / ch
        delayed = pipe[i % d]
        pipe[i % d] = w
        p += (delayed - p) * 0.25 / lag
        out[i] = p
    return out


def steady(layout, q, reading, head_on_body):
    """Node temperatures holding the sensor at `reading` with the heater on and no flow."""
    T = reading
    if layout == "fusion":
        # b = T; loss from the wall only, so the head (no loss of its own) sits at its neighbour's temperature.
        b = T
        w = b + q["kloss"] * (b - AMBIENT) / q["kwb"]
        return (w, b, b if head_on_body else w, T)
    # lasimona: w = T; the head loses kloss to the room and gains kh from the water; the element supplies it all.
    w = T
    h = (q["kh"] * w + q["kloss"] * AMBIENT) / (q["kh"] + q["kloss"])
    e = w + q["kh"] * (w - h) / q["kew"]
    return (e, w, h, T)


def run_model(layout, q, run, head_on_body):
    x0 = (run["ct"][0],) * 4 if run["cold"] else steady(layout, q, run["ct"][0], head_on_body)
    if layout == "fusion":
        y = sim_fusion(run["power"], run["flow"], q["Cb"], q["Cw"], q["Ch"], q["kwb"], q["kh"], q["kloss"], q["lag"],
                       q["dead"], q["tin"], AMBIENT, head_on_body, x0[0], x0[1], x0[2], x0[3])
    else:
        y = sim_lasimona(run["power"], run["flow"], q["Ce"], q["Cw"], q["Ch"], q["kew"], q["kh"], q["kloss"],
                         q["delay"], q["lag"], q["tin"], AMBIENT, x0[0], x0[1], x0[2], x0[3])
    i = np.minimum((run["t"] / DT).astype(int), len(y) - 1)
    return y[i]


def rms(layout, q, run, head_on_body):
    e = run_model(layout, q, run, head_on_body) - run["ct"]
    return float(np.sqrt(np.mean(e * e)))


def fit(layout, start, keys, runs, head_on_body):
    def unpack(x):
        q = dict(start)
        for k, v in zip(keys, x):
            q[k] = math.exp(v)
        return q

    def cost(x):
        q = unpack(x)
        if q.get("tin", 20) > 45 or q.get("lag", 1) > 60:
            return 1e6
        return math.sqrt(sum(rms(layout, q, r, head_on_body) ** 2 for r in runs) / len(runs))

    x0 = [math.log(max(start[k], 0.05)) for k in keys]
    res = minimize(cost, x0, method="Nelder-Mead",
                   options={"maxiter": 6000, "xatol": 1e-4, "fatol": 1e-5, "adaptive": True})
    return unpack(res.x), res.fun


def report(title, layout, q, fit_runs, check_runs, head_on_body, keys):
    print(f"\n== {title}")
    print("   " + ", ".join(f"{k} {q[k]:.4g}" for k in keys))
    for label, runs in (("fit", fit_runs), ("check", check_runs)):
        vals = [rms(layout, q, r, head_on_body) for r in runs]
        print(f"   {label:5s} rms {math.sqrt(sum(v * v for v in vals) / len(vals)):.2f} °C   " +
              "  ".join(f"{r['name'].split('-', 1)[1][:22]} {v:.2f}" for r, v in zip(runs, vals)))


def main():
    head_on_body = "--head-on-body" in sys.argv
    free_caps = "--free-capacities" in sys.argv
    fit_runs = [load(n) for n in FIT]
    check_runs = [load(n) for n in CHECK]
    hb = " (group head on the wall)" if head_on_body else ""

    fkeys = ["kwb", "kh", "kloss", "lag", "dead", "tin"]
    report("fusion, mdwasp's seeds" + hb, "fusion", FUSION, fit_runs, check_runs, head_on_body, fkeys)
    q, _ = fit("fusion", FUSION, fkeys + (["Cb", "Cw", "Ch"] if free_caps else []), fit_runs, head_on_body)
    report("fusion, conductances fitted, Fusion capacities" + hb if not free_caps else
           "fusion, everything fitted" + hb, "fusion", q, fit_runs, check_runs, head_on_body,
           ["Cb", "Cw", "Ch"] + fkeys)

    lkeys = ["Ce", "Cw", "Ch", "kew", "kh", "kloss", "delay", "lag", "tin"]
    report("lasimona, committed WARMUP_PLANT (inlet 30)", "lasimona", LASIMONA, fit_runs, check_runs, False, lkeys)
    q, _ = fit("lasimona", LASIMONA, lkeys, fit_runs, False)
    report("lasimona, refitted on these runs", "lasimona", q, fit_runs, check_runs, False, lkeys)


if __name__ == "__main__":
    main()
