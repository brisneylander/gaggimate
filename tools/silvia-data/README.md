# Silvia test data

Logged runs from the La Simona test machine, for fitting the boiler model and checking heater changes against real
data rather than only the simulator. One machine: a Rancilio Silvia V4 (230 V, 1100 W element, factory boiler
insulation) with a GaggiMate Pro Rev 1.1 and an Olab 35 W pump.

| Files | What |
|---|---|
| `warmup-*.csv` | Two logged warm-ups on 2026-11-02 (from 28 °C and from 63 °C), the data the three-node plant was fitted to |
| `pidcal-2026-12-08-*.csv` | Nine runs of mdwasp's PID Calibration profile comparing heater settings (stock, two hand-tuned PID sets, La Simona with Kf 0.7 and 1.0), warm and after cool-down flushes, then an integral-pause sweep (20, 10, 5, 1 s) |
| `coldstart-*.csv` | Cold starts with the PID Calibration profile: heat-up boost margins 5, 8 and 12, and La Simona 15's warm-up fixes |
| `daily-*.csv` | Everyday use: shots, steaming, flushes |
| `runs.json` | Each file's window, what it is, and the heater settings in force (heater fields only) |
| `bench/` | Bench flushes from 2026-10-29 (`t` in s from the start), the data the flush plant was fitted to |

The `*.csv` files are cut from the logger's daily logs ([tools/logger](../logger)) by
[scripts/pidcal/extract_dataset.py](../../scripts/pidcal/extract_dataset.py), which lists the windows. Columns:
`time` (local, Australia/Brisbane), `unix_ms`, `ct` boiler temperature shown, `tt` target, `hp` heater output %, `pr`
pressure (bar), `pt` pressure target, `fl` pump flow (ml/s, from the pump model, not a meter), `tf` flow target, `cw`
scale weight, `pw` predicted weight, `mode` (0 Standby, 1 Brew, 2 Steam, 3 Water), `active`, `state`, `phase` (profile
phase), `event`, `vo` volume, `rtx`/`lat` logger link diagnostics. Rows every ~0.5 s.

The temperatures are what the display shows; the sensor reads higher by the temperature offset in `runs.json` (5 °C
for the November warm-ups, which `fit_warmup.py` assumes; 6 °C for the December runs). The sensor sees the water
through about 4.6 s of delay and 15 s of lag, in 0.25 °C steps.

## Using it

```sh
python -I scripts/pidcal/warmup.py  tools/silvia-data/coldstart-2026-12-13-warmup-fixes.csv
python -I scripts/pidcal/analyse.py tools/silvia-data/pidcal-2026-12-08-2-stock.csv
python -I scripts/fit_plant.py tools/silvia-data/bench group
python -I scripts/fit_warmup.py tools/silvia-data/warmup-2026-11-02-0645.csv 06:45:00 1500 \
    tools/silvia-data/warmup-2026-11-02-0809.csv 08:09:00 400     # needs scipy
```

`fit_plant.py` on `bench/` gives the committed flush plant exactly. `fit_warmup.py` with the windows above gives
0.8 °C rms and parameters within about 15 % of the committed `WARMUP_PLANT`. The original fit's exact window lengths
weren't recorded.
