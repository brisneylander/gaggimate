"""Fit a BrewMpcModel (lib/GaggiMateController/src/mpc/BrewMpcModel.h) to logged Silvia runs (tools/silvia-data) and
print it as C++, ready to paste.

The model is the C++ one step for step: body, water and group head stores; the heater into one of them (heaterAt),
with an optional dead time (deadSteps); the sensor on one of them (sensorAt) through a transport delay (probeDeadS) and
a first-order lag (probeLagS); losses from the body (lossWPerK) and the group head (headLossWPerK); pump flow drawn
from the water and replaced at inletC. Each run is replayed open loop: the logged heater output (hp, %) and pump flow
(fl, ml/s) drive it, and it is compared with the logged reading (ct + the temperature offset in force, runs.json).
Runs from Standby start with everything at the reading; warm runs at the model's steady state holding it.

Fits on five cold starts and checks on six warm PID Calibration runs it hasn't seen.

usage: python -I scripts/fit_mpc_model.py [silvia|fusion|fusion-capacities]
  silvia             heater on Body (the element), sensor on the water behind a delay; everything fitted (default)
  fusion             mdwasp's layout (heater in the water, sensor on the body); everything fitted
  fusion-capacities  mdwasp's layout with his Fusion capacities fixed; conductances, lags, inlet fitted
needs numpy and scipy; numba makes it ~50x faster.
"""
import csv
import json
import math
import os
import sys

import numpy as np
from scipy.optimize import differential_evolution

try:
    from numba import njit
except ImportError:  # plain Python: same results, much slower
    def njit(*a, **k):
        return (lambda f: f) if not a or not callable(a[0]) else a[0]

DATA = os.path.join(os.path.dirname(__file__), "..", "tools", "silvia-data")
STEP_S = 0.25
FIT = ["coldstart-2026-12-10-boost12", "coldstart-2026-12-11-boost8", "coldstart-2026-12-13-warmup-fixes",
       "coldstart-2026-12-09-boost5", "warmup-2026-11-02-0645"]
# Not warmup-2026-11-02-0809: it steams (above 100 °C, not modelled).
CHECK = ["pidcal-2026-12-08-1-lasimona-kf07", "pidcal-2026-12-08-2-stock", "pidcal-2026-12-08-3-set-a",
         "pidcal-2026-12-08-4-set-b", "pidcal-2026-12-08-5-lasimona-kf10", "pidcal-2026-12-08-hold20"]

WATER, BODY = 0, 1  # MpcNode
# mdwasp's Silvia model from Fusion: capacities from CAD, conductances rough seeds.
FUSION = dict(bodyJPerK=448.0, waterJPerK=1375.0, headJPerK=600.0, heaterW=1100.0, ambientC=20.0, inletC=18.0,
              wallWPerK=40.0, headWPerK=20.0, lossWPerK=2.0, probeLagS=5.0, deadS=2.0, probeDeadS=0.0,
              headLossWPerK=0.0, heaterAt=WATER, sensorAt=BODY)
SILVIA = dict(FUSION, ambientC=22.0, heaterAt=BODY, sensorAt=WATER)

# Physical ranges for the search.
BOUNDS = dict(bodyJPerK=(20, 1500), waterJPerK=(800, 2000), headJPerK=(200, 3000), wallWPerK=(2, 200),
              headWPerK=(0.3, 30), lossWPerK=(0, 3), headLossWPerK=(0, 3), probeLagS=(1, 40), deadS=(0, 25),
              probeDeadS=(0, 25), inletC=(15, 40))
LAYOUTS = {
    "silvia": (SILVIA, ["bodyJPerK", "waterJPerK", "headJPerK", "wallWPerK", "headWPerK", "headLossWPerK",
                        "probeLagS", "probeDeadS", "inletC"], dict(lossWPerK=0.0, deadS=0.0)),
    "fusion": (FUSION, ["bodyJPerK", "waterJPerK", "headJPerK", "wallWPerK", "headWPerK", "lossWPerK", "probeLagS",
                        "deadS", "inletC"], dict(ambientC=22.0, probeDeadS=0.0, headLossWPerK=0.0)),
    "fusion-capacities": (FUSION, ["wallWPerK", "headWPerK", "lossWPerK", "probeLagS", "deadS", "inletC"],
                          dict(ambientC=22.0, probeDeadS=0.0, headLossWPerK=0.0)),
}


def load(name):
    meta = {m["file"]: m for m in json.load(open(os.path.join(DATA, "runs.json")))}[name + ".csv"]
    offset = float(meta["settings"]["temperatureOffset"])
    rows = [r for r in csv.DictReader(open(os.path.join(DATA, name + ".csv"))) if r["ct"] and not r["event"]]
    if name.startswith("warmup"):
        start = next(int(r["unix_ms"]) for r in rows if float(r["hp"] or 0) > 50) - 30000
    else:
        start = next(int(r["unix_ms"]) for r in rows if r["active"] == "1") - 30000
    active = [int(r["unix_ms"]) for r in rows if r["active"] == "1"]
    end = max(active) + 60000 if active else start + 1500000
    rows = [r for r in rows if start <= int(r["unix_ms"]) <= end]
    t = np.array([(int(r["unix_ms"]) - start) / 1000.0 for r in rows])
    ct = np.array([float(r["ct"]) + offset for r in rows])
    hp = np.array([float(r["hp"] or 0) / 100.0 for r in rows])
    fl = np.array([max(float(r["fl"] or 0), 0.0) for r in rows])
    n = int(t[-1] / STEP_S) + 1
    idx = np.clip(np.searchsorted(t, np.arange(n) * STEP_S, side="right") - 1, 0, len(t) - 1)
    return dict(name=name, t=t, ct=ct, duty=hp[idx], flow=fl[idx], cold=ct[0] < 60.0)


@njit(cache=True)
def simulate(duty, flow, p, x0, hold):
    """As BrewMpcPlant::step(). p: the model as an array (as_array); x0: body, water, head, reading."""
    cb, cw, ch, heater_w, amb, tin, kw, kh, lb, lag, dead_s, probe_dead_s, lh, heater_at, sensor_at = p
    n = len(duty)
    out = np.empty(n)
    hd = int(round(dead_s / 0.25))
    pdl = int(round(probe_dead_s / 0.25))
    b, w, h, probe = x0[0], x0[1], x0[2], x0[3]
    heat_pipe = np.full(max(hd, 1), hold)
    probe_pipe = np.full(max(pdl, 1), w if sensor_at == 0 else b)
    for i in range(n):
        q = duty[i] * heater_w
        if hd > 0:
            j = i % hd
            delayed = heat_pipe[j]
            heat_pipe[j] = q
            q = delayed
        draw = flow[i] * 4.18 * (w - tin) if flow[i] > 0 else 0.0
        wall = kw * (b - w)
        to_head = kh * (w - h)
        qb = q if heater_at == 1 else 0.0
        qw = q if heater_at == 0 else 0.0
        b += (qb - wall - lb * (b - amb)) * 0.25 / cb
        w += (qw + wall - to_head - draw) * 0.25 / cw
        h += (to_head - lh * (h - amb)) * 0.25 / ch
        sensed = w if sensor_at == 0 else b
        if pdl > 0:
            j = i % pdl
            delayed = probe_pipe[j]
            probe_pipe[j] = sensed
            sensed = delayed
        probe += (sensed - probe) * 0.25 / lag if lag > 0 else (sensed - probe)
        out[i] = probe
    return out


def as_array(q):
    return np.array([q["bodyJPerK"], q["waterJPerK"], q["headJPerK"], q["heaterW"], q["ambientC"], q["inletC"],
                     q["wallWPerK"], q["headWPerK"], q["lossWPerK"], q["probeLagS"], q["deadS"], q["probeDeadS"],
                     q["headLossWPerK"], float(q["heaterAt"]), float(q["sensorAt"])])


def settle(q, reading):
    """As BrewMpcPlant::settle(): body, water, head and the holding power with the sensed store at `reading`."""
    hb = 1.0 if q["heaterAt"] == BODY else 0.0
    kw, kh, lb, lh, a = q["wallWPerK"], q["headWPerK"], q["lossWPerK"], q["headLossWPerK"], q["ambientC"]
    A = np.array([[-(kw + lb), kw, 0.0, hb], [kw, -(kw + kh), kh, 1.0 - hb], [0.0, kh, -(kh + lh), 0.0],
                  [1.0 if q["sensorAt"] == BODY else 0.0, 1.0 if q["sensorAt"] == WATER else 0.0, 0.0, 0.0]])
    rhs = np.array([-lb * a, 0.0, -lh * a, reading])
    try:
        return np.linalg.solve(A, rhs)
    except np.linalg.LinAlgError:
        return np.array([reading, reading, reading, 0.0])


def rms(q, run):
    if run["cold"]:
        x0, hold = np.full(4, run["ct"][0]), 0.0
    else:
        b, w, h, hold = settle(q, run["ct"][0])
        x0 = np.array([b, w, h, run["ct"][0]])
    y = simulate(run["duty"], run["flow"], as_array(q), x0, hold)
    e = y[np.minimum((run["t"] / STEP_S).astype(int), len(y) - 1)] - run["ct"]
    return float(np.sqrt(np.mean(e * e)))


def set_rms(q, runs):
    v = [rms(q, r) for r in runs]
    return math.sqrt(sum(x * x for x in v) / len(v)), v


def as_cpp(q, name):
    node = lambda v: "MpcNode::Body" if v == BODY else "MpcNode::Water"
    dead_steps = int(round(q["deadS"] / STEP_S))
    return f"""constexpr BrewMpcModel {name} = {{
    {q['bodyJPerK']:.4g}f,  // bodyJPerK
    {q['waterJPerK']:.5g}f,  // waterJPerK
    {q['headJPerK']:.5g}f,  // headJPerK
    {q['heaterW']:.5g}f,  // heaterW
    {q['ambientC']:.4g}f, {q['inletC']:.4g}f,  // ambientC, inletC
    1.0f,  // topShare
    {q['wallWPerK']:.4g}f, 1.0f,  // wallWPerK, wallTopShare
    {q['headWPerK']:.4g}f,  // headWPerK
    {q['lossWPerK']:.4g}f,  // lossWPerK
    {q['probeLagS']:.4g}f,  // probeLagS
    {dead_steps},  // deadSteps ({q['deadS']:.3g} s)
    15.0f, 2.0f,  // flowPersistS, learnWPerKS (estimator, not fitted)
    {node(q['heaterAt'])}, {node(q['sensorAt'])}, MpcNode::Water,
    {q['probeDeadS']:.4g}f,  // probeDeadS
    {q['headLossWPerK']:.4g}f,  // headLossWPerK
    0.0f,  // portafilterJPerK
}};"""


def main():
    layout = sys.argv[1] if len(sys.argv) > 1 else "silvia"
    base, keys, fixed = LAYOUTS[layout]
    fit_runs = [load(n) for n in FIT]
    check_runs = [load(n) for n in CHECK]
    start = dict(base, **fixed)
    r, _ = set_rms(start, fit_runs)
    print(f"// starting values: fit {r:.2f} °C rms")

    def cost(x):
        q = dict(start, **dict(zip(keys, x)))
        r, _ = set_rms(q, fit_runs)
        return r if math.isfinite(r) else 1e6

    res = differential_evolution(cost, [BOUNDS[k] for k in keys], seed=1, maxiter=300, popsize=20, tol=1e-6)
    q = dict(start, **dict(zip(keys, res.x)))
    for label, runs in (("fit (cold starts)", fit_runs), ("check (warm PID Calibration)", check_runs)):
        r, v = set_rms(q, runs)
        print(f"// {label}: {r:.2f} °C rms   (" + ", ".join(f"{x:.2f}" for x in v) + ")")
    print(as_cpp(q, "BREW_MODEL_SILVIA" if layout == "silvia" else "BREW_MODEL_SILVIA_" + layout.upper().replace("-", "_")))


if __name__ == "__main__":
    main()
