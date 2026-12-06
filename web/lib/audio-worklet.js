// AudioWorklet side of the game's sound output (recompiler/runtime/host_web.c, host.h).
//
// The game's mixer runs in the wasm on the page's main thread and posts 44,100 Hz stereo
// frames at absolute positions: committed frames (final, up to the game's sound clock) and
// a speculative stretch beyond them, which the next commit normally replaces before it is
// heard. This processor plays about `latency` behind the committed position. It steers that
// lag back by resampling by at most 0.5 % (this also converts 44.1 kHz to the context's own
// rate), plays on into the speculation while commits stop arriving (a main-thread stall: an
// awaited file read, a long frame), and plays silence and keeps going in time when even the
// speculation runs out, so a long stall leaves a gap rather than a growing delay.
//
// Where it starts. The commit moves once a game frame and the device pulls a block every 3 ms,
// so the lag is a sawtooth a frame period high, and "latency" is its mean. A new output (and
// one started again after a pause or a hidden tab) does not pull evenly at first: Chrome's
// lost 10 to 25 ms in its first moments, while the game's clock ran on, and a playhead placed
// at the first block was that much further behind from then on. So it is placed (anchored)
// only once the commit and the device's clock have advanced together over STEADY commits,
// silence until then (30 to 80 ms, measured). If that does not happen within ANCHOR_WAIT it is
// placed anyway, as before. Its place is `latency` behind the commit, and that can be before the
// mix's first frame: a sound started in the game's first moments (the mix a few hundred ms old)
// with a longer latency than that. Positions below 0 are silence, and nothing is missing there.
//
// What the device pulls at a time. One block or several: a 5 ms device buffer takes one or two,
// a 10 ms one three or four, a phone or a wireless output more. Its clock, as a commit's message
// sees it, then moves in steps of that size, so "together" above and "behind" below are judged
// to within one pull (pullT: the largest of the last four, counted from the blocks that come
// within the same millisecond of Date.now()), and a pull of several blocks plays on average half
// of itself closer to the commit than its first block, which the placement allows for. Where a
// browser gives this thread a Date.now() in coarse steps (tens of ms, to hide its timers), the blocks
// of many pulls come "within the same millisecond" and that count is far too large. So the pull is
// taken as no more than the device's clock has stepped from one commit to the next: every such
// step is whole pulls, about a frame of them for a device that pulls less than a frame at a time.
// With a coarse clock that is what is left: a pull of 3 or 6 ms reads as 17.
//
// How it steers. On the lag smoothed over SMOOTH seconds, not on the lag of the block: the
// sawtooth would otherwise go straight into the ratio, sixty times a second (a vibrato; at
// the gain below, +-0.3 %). GAIN is per second of smoothed error: the full 0.5 % from 14 ms
// off, so an excess is worked off at 5 ms a second, and the last of it with a time constant
// of 3 s. (It was 0.05 on the unsmoothed lag: a 25 ms excess went at 1.25 ms a second, and
// took half a minute.)
//
// When the device has lost time. A device that misses its blocks (the page's process busy with a
// load, a slow machine) goes on from where it was, so the playhead is behind by what was missed,
// all of it at once. Steering works that off at 5 ms a second: a 100 ms loss at a battle load,
// which was measured, would be heard for 20 s of the fight (and was for a minute). So when the
// commits are back in step with the device's clock and each of the last STEADY came with the
// playhead more than LATE further behind than it should be, it is put where it belongs at once:
// the sound skips what the device missed anyway. A lag that is merely off by less is steered.
// A jump fades from the old place to the new over one block, and a start fades in.
//
// Messages in:  { type: 'write', at, data: Int16Array (interleaved L R) }
//               { type: 'commit', at }        frames before `at` are final
//               { type: 'resync' }            the game paused (hidden tab): start again from the commit
// Messages out: { type: 'stats', ... }        every half second: counts since the start, and
//                                             in `recent` the lag and the ratio since the last one

const RING = 1 << 17; // frames, about 3 s
const GAIN = 0.35;        // resampling per second of smoothed lag error, within +-0.5 %
const SMOOTH = 0.2;       // s: the lag's smoothing (the loop stays well damped below 0.7 s at this gain)
const STEADY = 3;         // commits in step with the device's clock before the playhead is placed
const STEADY_TOL = 0.002; // s: how far a commit's step and the clock's may differ, beyond one pull of the device
const ANCHOR_WAIT = 0.2;  // s: placed anyway after this
const LATE = 0.030;       // s: further behind than this (and one pull) for STEADY commits in step, and the playhead is put back

class MbrAudio extends AudioWorkletProcessor {
  constructor(options) {
    super();
    const o = options.processorOptions || {};
    this.srcRate = o.rate || 44100;
    this.latency = o.latency || 0.025;
    this.l = new Float32Array(RING);
    this.r = new Float32Array(RING);
    this.wend = 0;          // one past the highest frame written
    this.commit = -1;       // committed position
    this.commitTime = 0;    // currentTime when the commit last moved
    this.rd = 0;            // read position (frames, integer part); below 0 where the mix has not begun yet
    this.placed = false;    // has the playhead a place? (not before the first commits, nor after a resync)
    this.ph = 0;            // fractional part
    this.lagF = 0;          // the lag, smoothed (s)
    this.hist = [];         // the last commits and when they came: at, currentTime, at, ...
    this.tops = [];         // how far behind the playhead was as each of them came (s; NaN: not placed, or just placed)
    this.fade = 0;          // 1: this block fades in from silence; 2: from where the playhead was (fadeRd, fadePh)
    this.fadeRd = 0;
    this.fadePh = 0;
    this.waitFrom = -1;     // currentTime at the first block that found the playhead not placed
    this.s = { quanta: 0, underruns: 0, silence: 0, late: 0, held: 0, lagMin: Infinity, lagMax: -Infinity, lagSum: 0, aheadMin: Infinity,
               ratioMin: Infinity, ratioMax: -Infinity, writes: 0, written: 0, dropped: 0, changed: 0, underrunAt: [],
               anchors: 0, anchorsUnsteady: 0, anchorWait: 0, putBack: 0 };
    this.w = this.since();  // the same, since the last report
    this.called = 0;        // Date.now() at the last block
    this.run = 0;           // blocks in the device's pull that is going on
    this.pulls = [1, 1, 1, 1]; // blocks in its last four pulls
    this.pn = 0;
    this.pullN = 128 / sampleRate; // the largest of them, as time (s): the pull as counted
    this.steps = [0, 0, 0, 0]; // the device clock's last four steps from one commit to the next (s; those that were not 0)
    this.sn = 0;
    this.pullT = 128 / sampleRate; // the pull: as counted, and no more than the largest of those steps
    this.lastReport = 0;
    this.port.onmessage = (e) => this.onMessage(e.data);
  }

  // (msgs, busy: the messages taken and the ms they took, which is time the device's blocks wait
  // for; gapMax: the longest the device went between two blocks, ms by this thread's own clock)
  since() { return { quanta: 0, lagSum: 0, lagMin: Infinity, lagMax: -Infinity, ratioMin: Infinity, ratioMax: -Infinity, msgs: 0, busy: 0, gapMax: 0 }; }

  onMessage(m) {
    const t0 = Date.now();
    this.take(m);
    this.w.msgs++;
    this.w.busy += Date.now() - t0;
  }

  take(m) {
    if (m.type === 'write') {
      let at = m.at, d = m.data, n = d.length >> 1, off = 0;
      const lo = this.placed ? this.rd + 2 : 0; // what has been played or is being played stays
      if (at < lo) {
        // Too late: the device has played these positions. What it played was the speculation, so only
        // the frames that differ from it (a sound that began in between) are lost to the ear: `changed`.
        const k = Math.min(n, lo - at);
        for (let i = 0; i < k; i++) {
          const j = (at + i) & (RING - 1);
          if (at + i >= this.wend || this.l[j] !== d[2 * i] / 32768 || this.r[j] !== d[2 * i + 1] / 32768) this.s.changed++;
        }
        off = k; at += k; n -= k; this.s.dropped += k;
      }
      if (this.placed && at + n > this.rd + RING - 256) n = Math.max(0, this.rd + RING - 256 - at);
      for (let i = 0; i < n; i++) {
        const j = (at + i) & (RING - 1);
        this.l[j] = d[2 * (off + i)] / 32768;
        this.r[j] = d[2 * (off + i) + 1] / 32768;
      }
      if (n > 0 && at + n > this.wend) this.wend = at + n;
      this.s.writes++;
      this.s.written += n;
    } else if (m.type === 'commit') {
      if (m.at !== this.commit) {
        if (this.commit >= 0 && currentTime > this.commitTime) { this.steps[this.sn++ & 3] = currentTime - this.commitTime; this.setPull(); }
        this.commit = m.at; this.commitTime = currentTime;
        const h = this.hist, t = this.tops;
        h.push(m.at, currentTime);
        t.push(this.placed ? (m.at - this.rd - this.ph) / this.srcRate : NaN);
        if (h.length > 2 * (STEADY + 1)) { h.shift(); h.shift(); t.shift(); }
      }
    } else if (m.type === 'resync') {
      // (it comes more than once around a resume: one that finds the playhead not placed changes nothing)
      if (this.placed) { this.placed = false; this.hist.length = 0; this.tops.length = 0; this.waitFrom = -1; }
    }
  }

  // The device's pull, for the rules below: as counted, but no more than the largest of its
  // clock's last four steps from one commit to the next (see the top; none on record yet: as counted).
  setPull() {
    const q = this.steps, most = Math.max(q[0], q[1], q[2], q[3]);
    this.pullT = most > 0 ? Math.min(this.pullN, most) : this.pullN;
  }

  // Have the last STEADY commits come in step with the device's clock, the last of them just now?
  steady() {
    const h = this.hist, k = (h.length >> 1) - 1; // commit steps on record
    const tol = STEADY_TOL + this.pullT;
    if (k < STEADY || currentTime - this.commitTime >= 0.030 + this.pullT) return false;
    let sum = 0;
    for (let i = 1; i <= k; i++) {
      const d = (h[2 * i] - h[2 * i - 2]) / this.srcRate - (h[2 * i + 1] - h[2 * i - 1]);
      sum += d;
      if (Math.abs(d) > tol || Math.abs(sum) > tol) return false;
    }
    return true;
  }

  // Where the playhead belongs, in frames: the mean of the sawtooth is to be `latency`. Its top
  // is half a commit step above that, and the lag of this block is below the top by the time
  // since the commit came. A pull of several blocks is held with the mean of its blocks at
  // `latency`, so its first block belongs half the rest of the pull further behind. The time
  // since the commit is read off the device's clock, which stands still between pulls: the
  // place errs on the far side by half a pull on average, and the steering takes that off.
  // (Without commits in step there is no telling the step: `latency` behind the commit, as it
  // always was.)
  place(steady) {
    const h = this.hist, k = (h.length >> 1) - 1;
    let behind = this.latency;
    if (steady) behind += (h[2 * k] - h[0]) / k / this.srcRate / 2 - (currentTime - this.commitTime) + (this.pullT - 128 / sampleRate) / 2;
    this.tops.fill(NaN); // what was measured against the old place says nothing about the new
    this.lagF = this.latency;
    return this.commit - Math.round(behind * this.srcRate);
  }

  // Place the playhead for the first time (and after a resync), if the commits are in step with
  // the device's clock, or the wait is over.
  anchor() {
    if (this.waitFrom < 0) this.waitFrom = currentTime;
    const steady = this.steady();
    if (!steady && currentTime - this.waitFrom < ANCHOR_WAIT) return false;
    this.rd = this.place(steady);
    this.ph = 0;
    this.placed = true;
    this.fade = 1;
    const s = this.s;
    s.anchors++;
    if (!steady) s.anchorsUnsteady++;
    s.anchorWait = currentTime - this.waitFrom;
    this.waitFrom = -1;
    return true;
  }

  // Is the playhead further behind than LATE, by every one of the last STEADY commits in step?
  late() {
    const h = this.hist, t = this.tops, k = (h.length >> 1) - 1;
    if (t.length < STEADY + 1) return false;
    for (let i = 1; i <= k; i++) {
      const step = (h[2 * i] - h[2 * i - 2]) / this.srcRate;
      if (!(t[i] - (this.latency + step / 2) > LATE + this.pullT)) return false; // (NaN: no)
    }
    return this.steady();
  }

  process(inputs, outputs) {
    const out = outputs[0];
    const L = out[0], R = out[1] || out[0];
    const n = L.length;
    const called = Date.now();
    if (this.called) {
      const gap = called - this.called;
      if (gap > this.w.gapMax) this.w.gapMax = gap;
      if (gap > 1) { // a new pull by the device: the last one took `run` blocks
        const p = this.pulls;
        p[this.pn++ & 3] = this.run;
        this.run = 0;
        this.pullN = Math.max(p[0], p[1], p[2], p[3]) * n / sampleRate;
        this.setPull();
      }
    }
    this.called = called;
    this.run++;
    if (this.commit < 0) { L.fill(0); R.fill(0); return true; }
    if (!this.placed && !this.anchor()) { L.fill(0); R.fill(0); return true; }
    const s = this.s;
    let lag = (this.commit - this.rd) / this.srcRate;
    const stalled = currentTime - this.commitTime > 0.030 + this.pullT;
    let ratio = 1;
    if (!stalled) {
      const far = lag - this.latency > 0.150; // far behind, in step or not: back to the target lag
      if (far || this.late()) {
        this.fade = 2; this.fadeRd = this.rd; this.fadePh = this.ph;
        const to = this.place(far ? this.steady() : true);
        s.late += to - this.rd;
        if (!far) s.putBack++;
        this.rd = to;
        this.ph = 0;
        lag = (this.commit - this.rd) / this.srcRate;
      } else if (lag < this.latency - 0.150) { // ahead of the mix (a fast clock): wait for it
        L.fill(0); R.fill(0);
        s.held += n;
        this.lagF = lag;
        return true;
      }
      // (not while stalled: the lag then falls away under a commit that has stopped)
      this.lagF += (lag - this.lagF) * Math.min(1, n / sampleRate / SMOOTH);
      ratio = Math.min(1.005, Math.max(0.995, 1 + GAIN * (this.lagF - this.latency)));
    }
    s.quanta++;
    s.lagMin = Math.min(s.lagMin, lag); s.lagMax = Math.max(s.lagMax, lag); s.lagSum += lag;
    s.aheadMin = Math.min(s.aheadMin, (this.wend - this.rd) / this.srcRate);
    s.ratioMin = Math.min(s.ratioMin, ratio); s.ratioMax = Math.max(s.ratioMax, ratio);
    const w = this.w;
    w.quanta++; w.lagSum += lag;
    if (lag < w.lagMin) w.lagMin = lag;
    if (lag > w.lagMax) w.lagMax = lag;
    if (ratio < w.ratioMin) w.ratioMin = ratio;
    if (ratio > w.ratioMax) w.ratioMax = ratio;
    const step = ratio * this.srcRate / sampleRate;
    let rd = this.rd, ph = this.ph, missing = 0;
    for (let i = 0; i < n; i++) {
      const k = rd + Math.floor(ph);
      if (k < 0) { L[i] = 0; R[i] = 0; } // before the mix began: nothing there, and nothing missing
      else if (k + 1 >= this.wend) { L[i] = 0; R[i] = 0; missing++; }
      else {
        const f = ph - Math.floor(ph), a = k & (RING - 1), b = (k + 1) & (RING - 1);
        L[i] = this.l[a] + (this.l[b] - this.l[a]) * f;
        R[i] = this.r[a] + (this.r[b] - this.r[a]) * f;
      }
      ph += step;
    }
    if (this.fade) { // this block: in from silence, or over from where the playhead was
      const from = this.fade === 2;
      let po = this.fadePh;
      for (let i = 0; i < n; i++) {
        const g = (i + 1) / n;
        let lo = 0, ro = 0;
        if (from) {
          const k = this.fadeRd + Math.floor(po);
          if (k >= 0 && k + 1 < this.wend) {
            const f = po - Math.floor(po), a = k & (RING - 1), b = (k + 1) & (RING - 1);
            lo = this.l[a] + (this.l[b] - this.l[a]) * f;
            ro = this.r[a] + (this.r[b] - this.r[a]) * f;
          }
          po += step;
        }
        L[i] = lo + (L[i] - lo) * g;
        R[i] = ro + (R[i] - ro) * g;
      }
      this.fade = 0;
    }
    const whole = Math.floor(ph);
    this.rd = rd + whole;
    this.ph = ph - whole;
    if (missing) {
      s.underruns++;
      s.silence += missing;
      if (s.underrunAt.length < 32) s.underrunAt.push(currentTime);
    }
    if (currentTime - this.lastReport > 0.5) {
      this.lastReport = currentTime;
      this.port.postMessage({ type: 'stats', ...s, underrunAt: s.underrunAt.slice(), contextRate: sampleRate, time: currentTime, recent: this.w, smoothed: this.lagF, pull: this.pullT, pullCounted: this.pullN });
      this.w = this.since();
    }
    return true;
  }
}

registerProcessor('mbr-audio', MbrAudio);
