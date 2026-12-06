// node tools/pace_sim.mjs
// A model of the browser frame wait (runtime/host_web.c, js_host_frame_wait) against displays of
// several refresh rates: what happens after one long frame. `old` is the rule before 2026-12-03
// (the deadline is kept unless more than 250 ms behind), `new` the present one (a refresh a whole
// period late restarts the cadence). The two branches below are copies of that function's tick;
// keep them in step with it. Prints, for each display and hitch length: the steady frame rate,
// the frames that came less than a period after the one before in the 300 frames after the
// hitch (beyond the share the display's own cadence has of those), and the rate afterwards.
const period = 1000 / 60;
function run(rule, hz, hitchMs, seed = 1) {
  const R = 1000 / hz;
  let rnd = seed; const jitter = () => { rnd = (rnd * 1103515245 + 12345) & 0x7fffffff; return (rnd / 0x7fffffff - 0.5) * 0.3; };
  let now = 0, last = 0; const shown = [];
  const nextVsync = (t) => (Math.floor(t / R + 1e-9) + 1) * R;
  for (let f = 0; f < 600; f++) {
    // the frame's own work, then the wait
    now += f === 300 ? hitchMs : 3;
    for (;;) {
      const v = nextVsync(now); const ts = v + jitter(); now = v + 0.2;
      const target = last + period, late = ts - target;
      if (rule === 'old') {
        if (last === 0 || late > 250) { last = ts; break; }
        if (late < -1) continue;
        last = late < 1 ? ts : target; break;
      } else {
        if (last === 0 || late > 250 || late >= period - 1) { last = ts; break; }
        if (late < -1) continue;
        last = late < 1 ? ts : target; break;
      }
    }
    shown.push(now);
  }
  const d = shown.slice(1).map((t, i) => t - shown[i]);
  const before = d.slice(100, 290), after = d.slice(300);
  const mean = (a) => a.reduce((x, y) => x + y, 0) / a.length;
  const early = after.filter((x) => x < period - 2).length - Math.round(before.filter((x) => x < period - 2).length * after.length / before.length);
  return { fps: (1000 / mean(before)).toFixed(2), earlyAfterHitch: early, fpsAfter: (1000 / mean(d.slice(320))).toFixed(2) };
}
for (const hz of [60, 75, 90, 120, 144, 240]) {
  for (const hitch of [20, 40, 100, 200]) {
    const o = run('old', hz, hitch), n = run('new', hz, hitch);
    console.log(`${String(hz).padStart(3)} Hz, a ${String(hitch).padStart(3)} ms frame: steady ${o.fps} / ${n.fps} fps (old / new); frames that came early afterwards: ${o.earlyAfterHitch} / ${n.earlyAfterHitch}; later ${o.fpsAfter} / ${n.fpsAfter} fps`);
  }
}
