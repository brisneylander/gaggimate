"""Cut the Silvia test runs out of the GaggiMate logger's daily logs (tools/logger) into tools/silvia-data/.

The daily logs are large (one row every 0.5 s, all day); the dataset keeps only the windows the plant fits and the
heater tests use, plus the heater settings in force for each (from the logger's settings snapshots, heater fields only:
the snapshots also carry Wi-Fi and Home Assistant credentials, which are never copied).

usage: python -I scripts/pidcal/extract_dataset.py <logger logs dir> [<out dir, default tools/silvia-data>]
"""
import csv
import gzip
import json
import os
import sys

# (day, from, to, file name, what it is). Times are the logger's local time (Australia/Brisbane).
WINDOWS = [
    ("2026-11-02", "06:40:00", "07:30:00", "warmup-2026-11-02-0645",
     "Auto-wake warm-up from 28 °C, then holding at 93 (fit_warmup.py)"),
    ("2026-11-02", "08:05:00", "08:35:00", "warmup-2026-11-02-0809",
     "Warm-up from 63 °C, three shots, steam, back to brew (fit_warmup.py)"),
    ("2026-12-08", "18:22:00", "18:36:00", "pidcal-2026-12-08-1-lasimona-kf07", "PID Calibration, warm, La Simona Kf 0.7"),
    ("2026-12-08", "18:42:00", "18:56:00", "pidcal-2026-12-08-2-stock", "PID Calibration, warm, stock gains and Kf 0, extras off"),
    ("2026-12-08", "19:09:30", "19:23:00", "pidcal-2026-12-08-3-set-a", "PID Calibration, warm, set A 65/0.25/1000 Kf 1"),
    ("2026-12-08", "19:30:00", "19:44:00", "pidcal-2026-12-08-4-set-b", "PID Calibration, warm, set B 60/0.12/1300 Kf 0"),
    ("2026-12-08", "19:50:30", "20:04:00", "pidcal-2026-12-08-5-lasimona-kf10", "PID Calibration, warm, La Simona Kf 1.0"),
    ("2026-12-08", "20:43:00", "20:59:00", "pidcal-2026-12-08-6-cold-lasimona-kf10",
     "Cool-down flushes to ~64 °C, then PID Calibration, La Simona Kf 1.0"),
    ("2026-12-08", "21:01:30", "21:17:00", "pidcal-2026-12-08-7-cold-set-a",
     "Cool-down flushes to ~64 °C, then PID Calibration, set A"),
    ("2026-12-08", "21:24:00", "21:39:00", "pidcal-2026-12-08-8-cold-lasimona-kf07",
     "Cool-down flushes to ~64 °C, then PID Calibration, La Simona Kf 0.7"),
    ("2026-12-08", "21:39:00", "21:54:00", "pidcal-2026-12-08-9-cold-stock",
     "Cool-down flushes to ~64 °C, then PID Calibration, stock"),
    ("2026-12-08", "22:34:30", "22:47:00", "pidcal-2026-12-08-hold20", "PID Calibration, warm, La Simona Kf 1.0, integral pause 20 s"),
    ("2026-12-08", "22:47:00", "23:01:30", "pidcal-2026-12-08-hold10", "PID Calibration, warm, integral pause 10 s"),
    ("2026-12-08", "23:01:30", "23:16:30", "pidcal-2026-12-08-hold05", "PID Calibration, warm, integral pause 5 s"),
    ("2026-12-08", "23:16:30", "23:30:00", "pidcal-2026-12-08-hold01", "PID Calibration, warm, integral pause 1 s"),
    ("2026-12-09", "11:30:00", "11:44:00", "coldstart-2026-12-09-boost5",
     "Cold start from 31.5 °C (Standby), PID Calibration, boost margin default 5"),
    ("2026-12-09", "14:27:00", "14:42:55", "coldstart-2026-12-09-flushed-boost5",
     "Flush to ~66 °C, 180 s wait, PID Calibration, boost margin default 5"),
    ("2026-12-09", "14:42:50", "15:00:00", "coldstart-2026-12-09-flushed-boost12",
     "Flush to ~68 °C, 180 s wait, PID Calibration, boost margin 12"),
    ("2026-12-10", "06:14:00", "06:29:00", "coldstart-2026-12-10-boost12", "Overnight cold start from 22.2 °C, boost margin 12"),
    ("2026-12-11", "06:13:30", "06:29:00", "coldstart-2026-12-11-boost8", "Overnight cold start from 23.1 °C, boost margin 8"),
    ("2026-12-13", "06:13:30", "06:29:00", "coldstart-2026-12-13-warmup-fixes",
     "Overnight cold start from 23.3 °C, La Simona 15: margin 12, warm-up integral zone 5, group head from boost end"),
    ("2026-12-15", "06:13:30", "06:29:00", "coldstart-2026-12-15-lasimona16",
     "Overnight cold start from 23.0 °C, La Simona 16 (half the warm-up integral taken back on arrival), same settings; "
     "portafilter locked in"),
    ("2026-12-09", "07:55:00", "08:10:00", "daily-2026-12-09-0759", "Everyday use: shot, steam"),
    ("2026-12-12", "08:05:00", "08:16:00", "daily-2026-12-12-0810", "Everyday use: shot"),
    ("2026-12-13", "08:03:00", "08:30:00", "daily-2026-12-13-0806", "Everyday use: shot, steam, two flushes"),
]

HEATER_FIELDS = [
    "pid", "steamPid", "integralZone", "derivativeFilterS", "sensorDeadTimeS", "waterDeadTimeS", "modelHeaterW",
    "modelHeatRate", "modelLossW", "inletTempC", "integralHoldS", "boostMarginC", "warmupIntegralZoneC",
    "groupAfterBoost", "groupHeatCapacity", "groupCoupling", "valveDumpMl", "temperatureOffset", "pumpModelCoeffs",
    "heaterCoordinationEnabled", "targetWaterTemp", "targetSteamTemp", "machineProfileName",
]


def opener(path):
    return gzip.open(path, "rt") if path.endswith(".gz") else open(path)


def find(logs, name):
    for p in (os.path.join(logs, name), os.path.join(logs, name + ".gz")):
        if os.path.exists(p):
            return p
    raise SystemExit(f"missing {name} in {logs}")


def settings_at(logs, day, end):
    """Heater fields of the last settings snapshot at or before `end` that day. Snapshots lag a change by up to 10 min,
    so `end` is the end of the window's last active stretch (the run itself), not the window's start or end."""
    best = None
    with opener(find(logs, f"settings-{day}.json")) as f:
        for line in f:
            if not line.strip():
                continue
            d = json.loads(line)
            if d["time"][11:19] <= end:
                best = d
    if best is None:
        return None
    s = best["settings"]
    return dict(snapshot=best["time"], **{k: s[k] for k in HEATER_FIELDS if k in s})


def main():
    logs = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join("tools", "silvia-data")
    os.makedirs(out, exist_ok=True)
    manifest = []
    for day, start, end, name, note in WINDOWS:
        rows = 0
        last_active = end
        with opener(find(logs, f"{day}.csv")) as f, open(os.path.join(out, name + ".csv"), "w", newline="") as o:
            r = csv.reader(f)
            w = csv.writer(o, lineterminator="\n")
            w.writerow(next(r))
            for row in r:
                if start <= row[0][11:19] <= end:
                    w.writerow(row)
                    rows += 1
                    if len(row) > 12 and row[12] == "1":
                        last_active = row[0][11:19]
        manifest.append(dict(file=name + ".csv", day=day, start=start, end=end, rows=rows, what=note,
                             settings=settings_at(logs, day, last_active)))
        print(f"{name}: {rows} rows")
    with open(os.path.join(out, "runs.json"), "w") as f:
        json.dump(manifest, f, indent=1, ensure_ascii=False)
        f.write("\n")


if __name__ == "__main__":
    main()
