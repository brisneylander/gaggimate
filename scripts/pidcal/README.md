# PID Calibration tools

For mdwasp's PID Calibration profile (a 5-minute hold at 90 °C, then 1.5 and 3 ml/s draws of 5 s and 30 s with 60 s
rests), used to compare heater settings on the Silvia. Data: [tools/silvia-data](../../tools/silvia-data).

| Script | What |
|---|---|
| `analyse.py <csv> [run]` | Per draw: start, low, high, dip, overshoot, time back within 0.5 °C; then mean and worst error after the warm-up |
| `warmup.py <csv> [run]` | The warm-up: time to within 0.5 °C, peak and overshoot, when it stayed within 0.5 °C |
| `cold_morning_run.mjs` | Runs the profile from a cold machine: only below 40 °C in Standby; wakes it, runs, selects another profile afterwards. Node 22+; `GAGGIMATE_HOST`, `CAL_PROFILE`, `AFTER_PROFILE` |
| `extract_dataset.py <logs dir>` | Rebuilds `tools/silvia-data` from the logger's daily logs |

`[run]` picks the run within a log file (an active stretch with a `Warmup` phase); the default `-1` is the last.
