"""How a PID Calibration run (mdwasp's profile: 5 min hold at 90 °C, then 1.5 and 3 ml/s draws of 5 s and 30 s with
60 s rests) held its temperature: per draw the start, low, high, dip and overshoot (over the draw and the rest after it)
and how long until it stayed within 0.5 °C; then the mean and worst error after the warm-up.
usage: python -I scripts/pidcal/analyse.py <logger csv> [run index, default -1 = the last run in the file]
"""
import csv,sys
rows=[]
for r in csv.DictReader(open(sys.argv[1])):
    if r.get('event'): continue
    try: rows.append((int(r['unix_ms'])/1000, r['active']=='1', r['phase'] or '', float(r['ct']), float(r['tt']), float(r['hp'] or 0), float(r['fl'] or 0)))
    except: pass
# the PID Calibration run: an active stretch that contains a 'Warmup' phase
runs=[];cur=[]
for x in rows:
    if x[1]: cur.append(x)
    elif cur: runs.append(cur); cur=[]
runs=[r for r in runs if any(x[2]=='Warmup' for x in r)]
run=runs[int(sys.argv[2]) if len(sys.argv)>2 else -1]
t0=run[0][0]; T=run[0][4]
# split into segments by phase change
segs=[]
for x in run:
    if not segs or segs[-1][0]!=x[2] or (segs and x[0]-segs[-1][1][-1][0]>5): segs.append((x[2],[x]))
    else: segs[-1][1].append(x)
warm=[s for s in segs if s[0]=='Warmup'][0][1]
w_last60=[x[3] for x in warm if x[0]>=warm[-1][0]-60]
print(f"run at {t0:.0f}, target {T}, warmup last 60 s: {min(w_last60):.2f}..{max(w_last60):.2f}")
print(f"{'draw':16} {'start':>6} {'min':>6} {'max':>6} {'dip':>5} {'over':>5} {'back±0.5':>8}  (min/max over draw + following rest)")
for i,(name,xs) in enumerate(segs):
    if 'ml/s' not in name: continue
    after=xs+ (segs[i+1][1] if i+1<len(segs) and segs[i+1][0]=='Rest' else [])
    start=xs[0][3]; mn=min(x[3] for x in after); mx=max(x[3] for x in after)
    end_draw=xs[-1][0]; back=None
    for x in after:
        if x[0]>end_draw and abs(x[3]-T)<=0.5:
            if all(abs(y[3]-T)<=0.5 for y in after if y[0]>=x[0]): back=x[0]-end_draw; break
    print(f"{name:16} {start:6.2f} {mn:6.2f} {mx:6.2f} {T-mn:5.2f} {max(0,mx-T):5.2f} {('%.0fs'%back) if back is not None else 'not in rest':>8}")
allp=[x[3] for x in run if x[2]!='Warmup']
print(f"after warmup: mean abs error {sum(abs(v-T) for v in allp)/len(allp):.2f} °C, worst {max(abs(v-T) for v in allp):.2f} °C")
