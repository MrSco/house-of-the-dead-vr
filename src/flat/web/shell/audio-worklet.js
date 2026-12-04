// The browser build's sound (docs/web.md): an AudioWorkletProcessor on the browser's audio thread, reading the game's
// stereo ring (src/platform/web/platform_web.c: int32 w, r, cap, channels, then int16 samples) from the module's
// shared memory; and, for voice chat, one writing the microphone into a mono ring the same way. Silence while the
// ring is empty: the game thread hasn't filled it yet, or it is paused.
class HotdRing extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.capture = !!(options && options.processorOptions && options.processorOptions.capture);
    this.ring = null;
    this.port.onmessage = (e) => {
      const m = e.data;
      if (m.cmd === 'ring') {
        this.idx = new Int32Array(m.buffer, m.ptr, 4);
        this.data = new Int16Array(m.buffer, m.ptr + 16, m.cap * m.channels);
        this.cap = m.cap;
        this.ring = true;
      } else if (m.cmd === 'stop') {
        this.ring = null;
      }
    };
  }
  process(inputs, outputs) {
    if (this.capture) {
      const input = inputs[0] && inputs[0][0];
      if (this.ring && input) {
        let w = Atomics.load(this.idx, 0);
        for (let i = 0; i < input.length; i++, w++) {
          const s = Math.max(-1, Math.min(1, input[i]));
          this.data[(w >>> 0) % this.cap] = s < 0 ? s * 32768 : s * 32767;
        }
        Atomics.store(this.idx, 0, w);
      }
      return true;
    }
    const out = outputs[0];
    const l = out[0], r = out[1] || out[0];
    const n = l.length;
    if (!this.ring) { l.fill(0); if (r !== l) r.fill(0); return true; }
    const w = Atomics.load(this.idx, 0);
    let rd = Atomics.load(this.idx, 1);
    const have = (w - rd) | 0;
    const take = Math.min(have, n);
    for (let i = 0; i < take; i++, rd++) {
      const at = ((rd >>> 0) % this.cap) * 2;
      l[i] = this.data[at] / 32768;
      r[i] = this.data[at + 1] / 32768;
    }
    for (let i = take; i < n; i++) { l[i] = 0; r[i] = 0; }
    Atomics.store(this.idx, 1, rd);
    return true;
  }
}
registerProcessor('hotd-ring', HotdRing);
