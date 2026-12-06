// node tools/sound_servo_sim.mjs [audio-worklet.js] [latency ms]
// The sound worklet's own code (web/lib/audio-worklet.js, loaded as it is) against a model of the
// device and of the game's commits: where the playhead ends up after a start, after the device
// has lost time, after the game has stalled, and how much the resampling ratio moves meanwhile.
// A model, not a recording: it shows what the worklet's rules do with a given disturbance, not
// which disturbances a browser produces (PROGRESS-audio.md has those, measured).
//   the device: pulls a block of 128 frames every 128/44100 s of real time, or what a larger
//               buffer of its own takes at a time (5.3 ms: one or two blocks; 10 ms: three or
//               four; a phone or a wireless output: more), except in a gap, after which it goes
//               on from where it was (its clock has lost the gap);
//   the game:   a frame every 1/60 s (+-0.7 ms), which commits the mix up to real time and
//               writes the speculation up to 300 ms beyond it; no frames during a stall;
//   messages:   reach the worklet before the next block the device pulls (and see, as in a
//               browser, the context's time of that block, however long ago they were sent);
//   the clock:  the worklet's Date.now() reads real time in whole ms, or in the coarser steps
//               a browser that hides its timers may give (`clock`, ms).
// "excess": how far the playhead is behind the game's clock, less what it should be (the target
// and half a frame, the commit being half a frame old on average).
// "heads": what a lower target costs. A sound the game starts during a frame reaches the worklet
// with that frame's writes; if the device has played past the sound's first position by then,
// that much of its start is lost. For each frame: whether a sound started at the frame's very
// beginning would lose anything, and how much one started at a random moment loses on average.
import { fileURLToPath, pathToFileURL } from 'node:url';
const RATE = 44100, N = 128, Q = N / RATE, P = 1 / 60;
globalThis.sampleRate = RATE;
globalThis.currentTime = 0;
let REAL = 0;  // the model's real time (s): what the worklet's Date.now() reads,
let CLOCK = 1; // in steps of this many ms
Date.now = () => 1e9 + Math.floor(REAL * 1000 / CLOCK) * CLOCK;
let Cls = null;
globalThis.AudioWorkletProcessor = class { constructor() { this.port = { postMessage: (m) => this.port.out && this.port.out(m), onmessage: null }; } };
globalThis.registerProcessor = (name, c) => { Cls = c; };
const FILE = process.argv[2] || fileURLToPath(new URL('../../web/lib/audio-worklet.js', import.meta.url));
await import(pathToFileURL(FILE).href);
const LAT = Number(process.argv[3] || 25) / 1000;

// (origin: the mix position of real time 0. A second by default, as when the sound is started
// with the game long running; 0: the sound is there before the mix begins, and a playhead placed
// `latency` behind the first commits is before the mix's first frame.)
const isPlaced = (p) => (p.placed === undefined ? p.rd >= 0 : p.placed); // (a worklet from before the flag: -1 was "not placed")
function run({ seconds, gaps = [], stalls = [], resyncAt = [], firstFrameAt = 0, burst = 1, pull = 0, slow = 1, longEvery = 0, origin = RATE, lat = LAT, clock = 1 }) {
  if (!pull) pull = burst * Q; // real time between two pulls of the device
  CLOCK = clock;
  let rnd = 7; const jit = () => { rnd = (rnd * 1103515245 + 12345) & 0x7fffffff; return (rnd / 0x7fffffff - 0.5) * 0.0014; };
  const p = new Cls({ processorOptions: { rate: RATE, latency: lat } });
  const stats = [];
  p.port.out = (m) => { if (m.type === 'stats') stats.push(m); };
  const send = (m) => p.port.onmessage({ data: m });
  const out = [[new Float32Array(N), new Float32Array(N)]];
  const zeros = new Int16Array(2 * Math.ceil(RATE * 0.4));
  let blocks = 0, T = 0, dev = 0, nextFrame = firstFrameAt, specEnd = -1, queue = [], prevCommit = -1, frameNo = 0;
  const heads = { frames: 0, any: 0, mean: 0, worst: 0 }; // from 3 s on (frames of sound)
  const resyncs = resyncAt.slice();
  const samples = []; // [real time, playhead behind the game's clock (s)], every block
  while (T < seconds) {
    // the game, up to now
    while (nextFrame <= T) {
      const t = nextFrame;
      const st = stalls.find((s) => t >= s[0] && t < s[1]);
      if (st) { nextFrame = st[1]; continue; }
      const commit = Math.round(t * RATE) + origin; // the mix position of real time t
      const from = Math.max(0, specEnd, commit - Math.round(0.09 * RATE)), to = commit + Math.round(0.3 * RATE); // (the mix has no frames before 0)
      if (to > from) queue.push({ type: 'write', at: from, data: zeros.subarray(0, 2 * Math.min(to - from, zeros.length >> 1)) });
      specEnd = to;
      queue.push({ type: 'commit', at: commit });
      if (prevCommit >= 0 && t >= 3) queue.push({ probe: [prevCommit, commit] });
      prevCommit = commit;
      nextFrame = t + P * slow * (longEvery && ++frameNo % longEvery === 0 ? 2 : 1) + jit(); // (longEvery: every nth frame takes two periods)
    }
    while (resyncs.length && resyncs[0] <= T) { queue.push({ type: 'resync' }); resyncs.shift(); }
    const gap = gaps.find((g) => T >= g[0] && T < g[1]);
    if (gap) { T = gap[1]; continue; } // nothing pulled: real time passes, the device's clock does not
    REAL = T;
    globalThis.currentTime = blocks * Q; // between pulls the context's time is that of the next block
    for (const m of queue) {
      if (!m.probe) { send(m); continue; }
      if (!isPlaced(p)) continue;
      const [a, b] = m.probe, r = p.rd + 2; // (the worklet keeps what is below rd + 2)
      heads.frames++;
      if (r > a) { heads.any++; heads.worst = Math.max(heads.worst, r - a); heads.mean += r >= b ? r - (a + b) / 2 : (r - a) * (r - a) / (2 * (b - a)); }
    }
    queue = [];
    dev += pull; // what the device has asked for so far, in its own time: whole blocks of it are made now
    while ((blocks + 1) * Q <= dev + 1e-9) {
      globalThis.currentTime = blocks * Q;
      p.process([], out);
      blocks++;
    }
    T += pull;
    if (isPlaced(p)) samples.push([T, (T * RATE + origin - p.rd - p.ph) / RATE, p.rd]); // at the block's end: where the playhead now is
  }
  return { stats, samples, p, heads, lat };
}
const ms = (v) => (v * 1000).toFixed(1);
// the playhead behind the game's clock, less what it should be (the target and half a frame): the excess
const excess = (r, from, to) => { const a = r.samples.filter((x) => x[0] >= from && x[0] < to).map((x) => x[1] - r.lat - P / 2); return a.length ? a.reduce((x, y) => x + y, 0) / a.length : NaN; };
const settled = (r, from, within = 0.003) => { // seconds after `from` until the excess stays within `within` (averaged over 0.25 s)
  let last = null;
  for (let t = r.samples[r.samples.length - 1][0] - 0.25; t >= from; t -= 0.25) { if (Math.abs(excess(r, t, t + 0.25)) > within) { last = t + 0.25; break; } }
  return last === null ? 0 : last - from;
};
const ratio = (r, from) => { const a = r.stats.filter((m) => m.time >= from && m.recent && m.recent.quanta); if (!a.length) return 'n/a'; const sw = a.map((m) => m.recent.ratioMax - m.recent.ratioMin).sort((x, y) => x - y); return `${(sw[sw.length >> 1] * 100).toFixed(4)} %`; };
const firstSound = (r) => (r.samples.length ? r.samples[0][0] : NaN); // when the playhead was placed
const firstFrame = (r) => { const x = r.samples.find((y) => y[2] >= 0); return x ? x[0] : NaN; }; // when it reached the mix
const show = (name, r, t0) => {
  const s = r.stats[r.stats.length - 1] || {};
  console.log(`${name.padEnd(46)} excess after 0.5 s ${ms(excess(r, t0 + 0.25, t0 + 0.75)).padStart(6)} ms, 2 s ${ms(excess(r, t0 + 1.75, t0 + 2.25)).padStart(6)}, 5 s ${ms(excess(r, t0 + 4.75, t0 + 5.25)).padStart(6)}, 10 s ${ms(excess(r, t0 + 9.75, t0 + 10.25)).padStart(6)}; within 3 ms after ${settled(r, t0).toFixed(1).padStart(5)} s | late ${s.late} held ${s.held} underruns ${s.underruns} dropped ${s.dropped}${s.anchors !== undefined ? ` | placed ${s.anchors}x (${s.anchorsUnsteady} unsteady), last wait ${ms(s.anchorWait)} ms` : ''}`);
};
console.log(`target ${LAT * 1000} ms; ${FILE.split('/').slice(-3).join('/')}`);
{ const r = run({ seconds: 20 }); show('an even start', r, 0); console.log(`${''.padEnd(46)} first sound at ${ms(firstSound(r))} ms; ratio swing within a half second, median, from 5 s on: ${ratio(r, 5)}`); }
for (const g of [[0.012, 0.032], [0.006, 0.016], [0.02, 0.045]]) { const r = run({ seconds: 45, gaps: [g] }); show(`start, the device loses ${ms(g[1] - g[0])} ms at ${ms(g[0])} ms`, r, 0); }
{ const r = run({ seconds: 45, gaps: [[0.2, 0.22]] }); show('start, the device loses 20 ms at 200 ms', r, 0); }
{ const r = run({ seconds: 60, gaps: [[20, 20.035]] }); show('running, the device loses 35 ms', r, 20); }
{ const r = run({ seconds: 60, gaps: [[20, 20.12]] }); show('running, the device loses 120 ms', r, 20); }
{ const r = run({ seconds: 60, stalls: [[20, 20.3]] }); show('running, the game stalls for 300 ms', r, 20.3); }
{ const r = run({ seconds: 60, gaps: [[20, 22], [22.012, 22.032]], stalls: [[20, 22]], resyncAt: [22, 22.004] }); show('paused 2 s, resumed, the device loses 20 ms', r, 22); }

// devices with a buffer of their own: a start, then a loss of 60 ms at 30 s and one of 120 ms at 45 s
const DEVICES = [['5.3 ms at a time', 0.016 / 3], ['10 ms at a time', 0.010], ['4 blocks at a time', 4 * Q], ['8 blocks at a time', 8 * Q], ['16 blocks at a time', 16 * Q], ['32 blocks at a time', 32 * Q]];
for (const [name, pull] of DEVICES) {
  const r = run({ seconds: 60, pull, gaps: [[30, 30.06], [45, 45.12]] });
  show(`a device that pulls ${name}`, r, 0);
  const s = r.stats[r.stats.length - 1];
  console.log(`${''.padEnd(46)} pull as the worklet counts it ${ms(s.pull)} ms; after it loses 60 ms at 30 s: excess after 0.5 s ${ms(excess(r, 30.3, 30.8))} ms, 5 s ${ms(excess(r, 34.8, 35.3))}, 10 s ${ms(excess(r, 39.8, 40.3))}; after 120 ms at 45 s: 0.5 s ${ms(excess(r, 45.4, 45.9))}, 5 s ${ms(excess(r, 49.8, 50.3))}; put back ${s.putBack}x; ratio ${s.ratioMin.toFixed(4)}..${s.ratioMax.toFixed(4)}`);
}
{ const r = run({ seconds: 40, slow: 2 }); show('the game at 30 frames a second', r, 0); const s = r.stats[r.stats.length - 1]; console.log(`${''.padEnd(46)} put back ${s.putBack}x`); }
{ const r = run({ seconds: 40, slow: 0.5 }); show('the game at 120 frames a second', r, 0); const s = r.stats[r.stats.length - 1]; console.log(`${''.padEnd(46)} put back ${s.putBack}x`); }

// the heads of new sounds (see the top): devices that pull one block or several at a time, the game
// at an even 60 frames a second and with every tenth frame taking two periods
console.log('\nthe start of a new sound, in ordinary play (60 s each):');
for (const longEvery of [0, 10]) for (const [name, pull] of [['1 block at a time', Q], ...DEVICES]) {
  const r = run({ seconds: 60, pull, longEvery }), h = r.heads;
  console.log(`  ${(longEvery ? `every ${longEvery}th frame twice as long` : 'even frames').padEnd(32)} device pulls ${name.padEnd(20)} (${ms(pull).padStart(4)} ms): a sound started at a frame's very beginning loses something in ${(100 * h.any / h.frames).toFixed(1).padStart(5)} % of frames, at most ${ms(h.worst / RATE).padStart(4)} ms; one started at a random moment loses ${(1000 * h.mean / h.frames / RATE).toFixed(2)} ms on average; mean excess ${ms(excess(r, 10, 60))} ms`);
}

// the sound is there before the mix begins (a page that starts both at once), with a latency longer
// than the first commits are old: the playhead belongs before the mix's first frame, plays silence
// up to it, and is placed once
console.log('\nthe sound started before the mix (positions from 0):');
for (const lat of [0.025, 0.06, 0.3, 0.5]) {
  const r = run({ seconds: 20, origin: 0, lat }), s = r.stats[r.stats.length - 1], neg = r.samples.filter((x) => x[2] < 0);
  console.log(`  latency ${String(lat * 1000).padStart(3)} ms: placed ${s.anchors}x (${s.anchorsUnsteady} unsteady) at ${ms(firstSound(r))} ms${neg.length ? `, ${ms(-neg[0][2] / RATE)} ms before the mix's first frame, which it plays at ${ms(firstFrame(r))} ms` : ', within the mix'}; excess after 0.5 s ${ms(excess(r, 0.5, 1))} ms, 2 s ${ms(excess(r, 1.75, 2.25))}, 10 s ${ms(excess(r, 9.75, 10.25))} | late ${s.late} held ${s.held} underruns ${s.underruns} dropped ${s.dropped} (changed ${s.changed})`);
}

// a worklet clock in coarse steps: the blocks of several pulls then come "within the same
// millisecond", and the pull is counted too large. The sound starts a quarter second after the
// output (the clock has stepped by then: a start before its first step counts nothing yet), the
// device loses 20 ms just after; the page is paused for 2 s at 20 s (the playhead is placed again),
// and the device loses 60 ms at 40 s (which is put back at once where the pull is known)
console.log('\nthe worklet\'s clock in coarse steps:');
for (const clock of [1, 17, 33, 100]) for (const [name, pull] of [['1 block at a time', Q], ['5.3 ms at a time', 0.016 / 3], ['32 blocks at a time', 32 * Q]]) {
  const r = run({ seconds: 55, pull, clock, firstFrameAt: 0.25, gaps: [[0.262, 0.282], [20, 22], [22.012, 22.032], [40, 40.06]], stalls: [[20, 22]], resyncAt: [22, 22.004] }), s = r.stats[r.stats.length - 1];
  console.log(`  clock in steps of ${String(clock).padStart(3)} ms, device pulls ${name.padEnd(19)}: pull ${ms(s.pull).padStart(5)} ms${s.pullCounted !== undefined ? ` (counted ${ms(s.pullCounted).padStart(5)})` : ''}; start: excess after 0.5 s ${ms(excess(r, 0.5, 1)).padStart(6)} ms, 2 s ${ms(excess(r, 2, 2.5)).padStart(6)}, 5 s ${ms(excess(r, 5, 5.5)).padStart(6)}; resumed at 22 s: 0.5 s ${ms(excess(r, 22.25, 22.75)).padStart(6)}, 2 s ${ms(excess(r, 23.75, 24.25)).padStart(6)}, 5 s ${ms(excess(r, 26.75, 27.25)).padStart(6)}; loses 60 ms at 40 s: 0.5 s ${ms(excess(r, 40.3, 40.8)).padStart(6)}, 5 s ${ms(excess(r, 44.8, 45.3)).padStart(6)}, 10 s ${ms(excess(r, 49.8, 50.3)).padStart(6)} | placed ${s.anchors}x (${s.anchorsUnsteady} unsteady), put back ${s.putBack}x, underruns ${s.underruns}`);
}
