// Main-thread side of the game's sound output: the runtime (recompiler/runtime/host_web.c)
// calls audioOpen / audioWrite / audioCommit on the host object; this module forwards the
// frames to an AudioWorklet (lib/audio-worklet.js) by message. No shared memory, so the page
// needs no cross-origin isolation.
//
// Browsers start audio only after a user gesture, so the context is created on the first
// click or key press on the page (or the sound button). Until then the game runs and mixes
// as usual and its output is dropped, except the last second, which is handed to the worklet
// when it starts so the sound begins without a gap. Nothing the game sees depends on whether
// or when audio starts.
//
// Writes are collected and posted in a microtask: the wasm runs without returning to the
// event loop except where it suspends (frame wait, awaited file read, fiber switch), and
// that is exactly when microtasks run.

const RATE_DEFAULT = 44100;

export function createAudioOutput({ workletUrl, latency = 0.025, mute = false, volume = 1, onState = () => {} }) {
  const a = {
    rate: RATE_DEFAULT, latency, state: 'off', ctx: null, node: null, port: null,
    pending: [], commit: -1, queued: false, backlog: [], stats: null, trace: [], error: null,
  };

  const flush = () => {
    a.queued = false;
    if (!a.port) return;
    for (const w of a.pending) a.port.postMessage({ type: 'write', at: w.at, data: w.data }, [w.data.buffer]);
    a.pending.length = 0;
    if (a.commit >= 0) a.port.postMessage({ type: 'commit', at: a.commit });
  };
  const queue = () => {
    if (!a.queued) { a.queued = true; queueMicrotask(flush); }
  };

  // ---- called by the runtime
  a.open = (rate, lat) => {
    a.rate = rate;
    if (lat > 0) a.latency = lat;
    a.state = 'waiting';
    onState(a);
    return 0;
  };
  a.write = (at, view) => {
    const data = view.slice(); // a copy: the view is into wasm memory
    if (a.port) { a.pending.push({ at, data }); queue(); return; }
    a.backlog.push({ at, data });
    const keepFrom = at + (data.length >> 1) - a.rate; // the last second is enough to start from
    while (a.backlog.length && a.backlog[0].at + (a.backlog[0].data.length >> 1) < keepFrom) a.backlog.shift();
  };
  a.commitTo = (at) => { a.commit = at; if (a.port) queue(); };

  // ---- the user gesture
  a.start = async () => {
    if (a.state !== 'waiting') return;
    a.state = 'starting';
    onState(a);
    try {
      const AC = window.AudioContext || window.webkitAudioContext;
      if (!AC || !('audioWorklet' in AC.prototype)) throw new Error('this browser has no AudioWorklet');
      let ctx;
      try { ctx = new AC({ sampleRate: a.rate, latencyHint: 'interactive' }); } catch { ctx = new AC({ latencyHint: 'interactive' }); }
      a.ctx = ctx;
      const resumed = ctx.resume(); // inside the gesture's handler: some browsers insist
      await ctx.audioWorklet.addModule(workletUrl);
      const node = new AudioWorkletNode(ctx, 'mbr-audio', {
        numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2],
        processorOptions: { rate: a.rate, latency: a.latency },
      });
      const gain = mute ? 0 : volume; // volume: the settings page's master volume
      if (gain !== 1) { const g = ctx.createGain(); g.gain.value = gain; node.connect(g).connect(ctx.destination); } else node.connect(ctx.destination);
      node.port.onmessage = (e) => {
        const m = e.data;
        if (m.type !== 'stats') return;
        a.stats = m;
        // for a run's report (summary): how far behind the mix the device played, half second by
        // half second, in ms: [context time s, mean, min, max, ratio min, ratio max, skipped (late),
        // waited (held), underruns, dropped (those four counted since the start), messages taken, the
        // ms they took, the device's longest gap between two blocks in ms, the page's clock in ms,
        // and of the dropped frames those that differed from what was played (changed, since the start)]
        const r = m.recent;
        if (r && r.quanta && a.trace.length < 4000) {
          a.trace.push([+m.time.toFixed(2), +(r.lagSum / r.quanta * 1000).toFixed(1), +(r.lagMin * 1000).toFixed(1), +(r.lagMax * 1000).toFixed(1),
            +r.ratioMin.toFixed(5), +r.ratioMax.toFixed(5), m.late, m.held, m.underruns, m.dropped, r.msgs, r.busy, r.gapMax, Math.round(performance.now()), m.changed]);
        }
      };
      a.node = node;
      a.port = node.port;
      for (const w of a.backlog) a.pending.push(w);
      a.backlog.length = 0;
      flush();
      if (ctx.state !== 'running') { a.state = 'starting'; onState(a); } // waiting for a gesture (autostart)
      await resumed;
      a.state = 'on';
      onState(a);
    } catch (e) {
      a.error = e && e.message || String(e);
      a.state = 'failed';
      onState(a);
    }
  };

  // a hidden tab stops requestAnimationFrame and so the game: stop the output with it
  document.addEventListener('visibilitychange', () => {
    if (!a.ctx) return;
    if (document.visibilityState === 'hidden') a.ctx.suspend();
    else { if (a.port) a.port.postMessage({ type: 'resync' }); a.ctx.resume(); }
  });

  a.summary = () => ({
    state: a.state, error: a.error, mute, volume,
    contextRate: a.ctx ? a.ctx.sampleRate : null,
    baseLatency: a.ctx && a.ctx.baseLatency !== undefined ? a.ctx.baseLatency : null,
    outputLatency: a.ctx && a.ctx.outputLatency !== undefined ? a.ctx.outputLatency : null,
    latencyTarget: a.latency,
    worklet: a.stats,
    trace: a.trace,
  });
  return a;
}
