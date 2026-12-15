// Cold-morning PID Calibration run (La Simona's current settings): only if the boiler is cold (< 40 °C, in
// Standby overnight). Wakes the machine into Brew with PID Calibration selected and starts at once, so the profile's
// 5-minute warm-up heats from cold. Afterwards Silvia Daily 18-36 (the startup profile) is selected and the machine stays in Brew
// (the 06:45 auto-wakeup would wake it anyway). Run with Node 22+ (built-in WebSocket) anywhere that reaches the machine,
// e.g. inside the logger container (tools/logger).
// Environment: GAGGIMATE_HOST (default 192.168.20.34), CAL_PROFILE (the PID Calibration profile's id on the machine),
// AFTER_PROFILE (selected afterwards; the defaults are the ids on the La Simona test Silvia).
const HOST = process.env.GAGGIMATE_HOST || "192.168.20.34";
const CAL = process.env.CAL_PROFILE || "CH2cgL4Gnt", LEVER = process.env.AFTER_PROFILE || "xU6srHzrLE";
const stamp = () => new Date().toISOString().slice(11, 19) + "Z", log = (...a) => console.log(stamp(), ...a);
const sleep = ms => new Promise(r => setTimeout(r, ms));
const ws = new WebSocket(`ws://${HOST}/ws`); let st = {}; const waiters = [];
ws.onmessage = e => { let m; try { m = JSON.parse(e.data); } catch { return; }
  if (m.tp === "evt:status") { if (m.ct !== undefined) st.ct = m.ct; if (m.m !== undefined) st.mode = m.m; if (m.process !== undefined) { st.active = !!(m.process && m.process.a); st.phase = (m.process && m.process.l) || ""; } }
  const i = waiters.findIndex(([r]) => r === m.rid); if (i >= 0) { waiters[i][1](m); waiters.splice(i, 1); } };
const req = o => new Promise(res => { waiters.push([o.rid, res]); ws.send(JSON.stringify(o)); setTimeout(() => res({ error: "no reply" }), 10000); });
const until = async (fn, ms) => { const end = Date.now() + ms; while (Date.now() < end) { if (fn()) return true; await sleep(500); } return false; };
setTimeout(() => { log("timeout"); process.exit(1); }, 30 * 60000);
ws.onopen = async () => {
  await until(() => st.ct !== undefined, 15000);
  log("boiler", st.ct, "mode", st.mode);
  if (!(st.ct < 40) || st.mode !== 0) { log("not cold and idle (needs < 40 °C in Standby), skipping"); process.exit(2); }
  log("select PID Calibration:", (await req({ tp: "req:profiles:select", id: CAL, rid: "s" })).error || "ok");
  ws.send(JSON.stringify({ tp: "req:change-mode", mode: 1 }));
  if (!await until(() => st.mode === 1, 15000)) { log("didn't wake"); process.exit(1); }
  ws.send(JSON.stringify({ tp: "req:process:activate" }));
  if (!await until(() => st.active, 20000)) { log("process didn't start"); process.exit(1); }
  log("started from", st.ct); let last = "";
  while (st.active) { if (st.phase !== last) { log("phase:", st.phase, "ct", st.ct?.toFixed(2)); last = st.phase; } await sleep(500); }
  log("finished, ct", st.ct);
  log("select the profile for afterwards:", (await req({ tp: "req:profiles:select", id: LEVER, rid: "l" })).error || "ok");
  process.exit(0);
};
