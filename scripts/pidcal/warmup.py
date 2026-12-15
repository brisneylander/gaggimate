"""The warm-up of a PID Calibration run: time to within 0.5 °C of the target, peak and overshoot, and when it stayed
within 0.5 °C.
usage: python -I scripts/pidcal/warmup.py <logger csv> [run index, default -1 = the last run in the file]
"""
import csv,sys
rows=[]
for r in csv.DictReader(open(sys.argv[1])):
    if r.get('event'): continue
    try: rows.append((int(r['unix_ms'])/1000, r['active']=='1', r['phase'] or '', float(r['ct']), float(r['tt'] or 0)))
    except: pass
runs=[];cur=[]
for x in rows:
    if x[1]: cur.append(x)
    elif cur: runs.append(cur); cur=[]
runs=[r for r in runs if any(x[2]=='Warmup' for x in r)]
w=[x for x in runs[int(sys.argv[2]) if len(sys.argv)>2 else -1] if x[2]=='Warmup']; t0=w[0][0]; T=w[-1][4]
reach=next((x[0]-t0 for x in w if x[3]>=T-0.5),None); pk=max(w,key=lambda x:x[3])
settle=None
for x in w:
    if x[0]-t0>(reach or 0) and all(abs(y[3]-T)<=0.5 for y in w if y[0]>=x[0]): settle=x[0]-t0; break
print(f"warm-up from {w[0][3]:.2f}: reached {T-0.5} at {reach if reach is None else round(reach)}s, peak {pk[3]:.2f} at {pk[0]-t0:.0f}s (overshoot {max(0,pk[3]-T):.2f}), held ±0.5 from {settle if settle is None else round(settle)}s, end {w[-1][3]:.2f}")
