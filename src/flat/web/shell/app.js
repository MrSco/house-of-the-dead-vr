// The browser build's page (docs/web.md). It checks the browser can run the game, loads the module (hotdvr.js and
// hotdvr.wasm, built by scripts/build_web.py), keeps the app's files folder (/data: the ROM set, saves, settings) in
// IndexedDB, takes the player's own ROM set before the first start (never uploaded anywhere), and gives the module
// what only JavaScript has (src/platform/web/platform_web.c, src/flat/web/main_web.c, src/net/net_sock_web.c call
// these Module.hotd* hooks):
//  - sound out and the microphone through an AudioWorklet (audio-worklet.js) on rings in the module's shared memory;
//  - online play's UDP datagrams over WebSockets to a UDP bridge (tools/web/udp_bridge.py): config.js's `bridge`, or
//    ?bridge=wss://... (kept in this browser), "same" for the page's own server's /udp;
//  - game pads' rumble (the Gamepad API), Xbox pads' trigger rumble, a DualSense's adaptive triggers (WebHID, once
//    the player connects it with the button that shows when one is plugged in), a phone's gyroscope and vibration;
//  - full screen, the system pointer over the picture, the ROM set's file picker, starting again (a reload);
//  - a crash report to the project's relay (/v1/reports) when the module dies, if the SYSTEM tab's Crash reports is on.
// ?join=CODE joins that online room once the game has started (a host's invite link); ?debuglog=1 keeps every line.
'use strict';
(() => {
  const CFG = Object.assign({ bridge: '', reports: '/v1/reports', module: 'hotdvr.js' }, window.HOTD_CONFIG || {});
  const BUILD = Object.assign({ version: '', commit: '', build_id: '' }, window.HOTD_BUILD || {});
  const qs = new URLSearchParams(location.search);
  const $ = (id) => document.getElementById(id);
  const SECTIONS = ['need', 'loading', 'rom', 'start', 'fatal'];
  const show = (id) => { $('card').hidden = !id; for (const s of SECTIONS) $(s).hidden = s !== id; };
  const store = {
    get(k) { try { return localStorage.getItem(k); } catch (e) { return null; } },
    set(k, v) { try { if (v == null) localStorage.removeItem(k); else localStorage.setItem(k, v); } catch (e) { /* private window */ } },
  };
  const session = {
    get(k) { try { return sessionStorage.getItem(k); } catch (e) { return null; } },
    set(k, v) { try { if (v == null) sessionStorage.removeItem(k); else sessionStorage.setItem(k, v); } catch (e) { /* none */ } },
  };

  // ------------------------------------------------------------ the log (the last lines go into a crash report)
  const LOG_KEEP = 200;
  const logLines = [];
  const debug = qs.get('debuglog') === '1';
  function log(text) {
    const line = String(text);
    logLines.push(line);
    if (logLines.length > LOG_KEEP) logLines.shift();
    if (debug || /^E /.test(line)) console.log(line);
  }
  let toastTimer = 0;
  function toast(text, ms = 4000) {
    const t = $('toast');
    t.textContent = text;
    t.hidden = false;
    clearTimeout(toastTimer);
    if (ms) toastTimer = setTimeout(() => { t.hidden = true; }, ms);
  }
  function fatal(why) {
    $('fatal-why').textContent = why;
    show('fatal');
  }
  $('fatal-reload').addEventListener('click', () => location.reload());

  // ------------------------------------------------------------ what the browser must have
  function missing() {
    if (typeof WebAssembly !== 'object') return 'WebAssembly';
    if (!window.crossOriginIsolated || typeof SharedArrayBuffer === 'undefined')
      return 'shared memory between threads (the page must be served cross-origin isolated: COOP and COEP headers)';
    if (!document.createElement('canvas').getContext('webgl2')) return 'WebGL 2';
    if (typeof AudioWorkletNode === 'undefined') return 'Web Audio worklets';
    if (!window.indexedDB) return 'IndexedDB (a private window may not have it)';
    return '';
  }

  // ------------------------------------------------------------ the bridge online play travels through
  // (?bridge= is kept only once the player agrees: a bridge sees their address and carries their game and voice, so
  // a link alone never sends them through someone else's)
  if (qs.get('bridge') !== null) {
    const want = qs.get('bridge');
    if (!want || want === CFG.bridge) store.set('hotd.bridge', null);
    else if (want !== store.get('hotd.bridge') &&
             confirm('Play online through the bridge at ' + want + '?\n\nIt will see your address and carry your game and voice chat. Cancel keeps this page\'s own.'))
      store.set('hotd.bridge', want);
  }
  function bridgeUrl() {
    let b = store.get('hotd.bridge') || CFG.bridge || '';
    if (b === 'same') b = (location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/udp';
    return b;
  }

  // ------------------------------------------------------------ the files folder in IndexedDB
  let M = null;
  let syncing = Promise.resolve();
  function sync() {   // (one at a time: IDBFS refuses a second while one runs)
    syncing = syncing.then(() => new Promise((done) => {
      if (!M) return done();
      M.FS.syncfs(false, (err) => { if (err) log('E files: not saved (' + err + ')'); done(); });
    }));
    return syncing;
  }
  const exists = (p) => { try { M.FS.stat(p); return true; } catch (e) { return false; } };
  const romName = () => ['hotd.zip', 'hotd.7z'].find((n) => exists('/data/arcade/' + n)) || '';

  // ------------------------------------------------------------ the ROM set
  async function takeRom(file) {
    const err = $('rom-error');
    err.hidden = true;
    const name = (file && file.name || '').toLowerCase();
    const is7z = name.endsWith('.7z'), isZip = name.endsWith('.zip');
    const no = (why) => { err.textContent = why; err.hidden = false; return false; };
    if (!is7z && !isZip) return no('That isn\'t a .zip or .7z file. Your ROM set is hotd.zip or hotd.7z, MAME\'s set of the game.');
    if (file.size < 1 << 20 || file.size > 512 << 20) return no('That file is not the size of a ROM set of the game.');
    const bytes = new Uint8Array(await file.arrayBuffer());
    const zipMagic = bytes[0] === 0x50 && bytes[1] === 0x4b, sevenMagic = bytes[0] === 0x37 && bytes[1] === 0x7a && bytes[2] === 0xbc;
    if (isZip ? !zipMagic : !sevenMagic) return no('That file is not a ' + (isZip ? 'zip' : '7z') + ' archive.');
    try { M.FS.mkdirTree('/data/arcade'); } catch (e) { /* there */ }
    for (const n of ['hotd.zip', 'hotd.7z']) if (exists('/data/arcade/' + n)) M.FS.unlink('/data/arcade/' + n);
    M.FS.writeFile('/data/arcade/' + (is7z ? 'hotd.7z' : 'hotd.zip'), bytes);
    log('ROM set: ' + file.name + ' (' + bytes.length + ' bytes) kept in this browser');
    await sync();
    return true;
  }
  function romCard() {
    show('rom');
    const drop = $('drop'), input = $('rom-file');
    input.onchange = async () => { if (input.files[0] && await takeRom(input.files[0])) readyCard(); input.value = ''; };
    drop.ondragover = (e) => { e.preventDefault(); drop.classList.add('over'); };
    drop.ondragleave = () => drop.classList.remove('over');
    drop.ondrop = async (e) => {
      e.preventDefault();
      drop.classList.remove('over');
      const f = e.dataTransfer.files[0];
      if (f && await takeRom(f)) readyCard();
    };
  }
  function readyCard() {
    show('start');
    const join = qs.get('join');
    $('start-title').textContent = join ? 'Join room ' + join.toUpperCase() : 'Ready';
    $('start-what').textContent = 'Your ROM set (' + romName() + ') is in this browser.' + (join ? ' Play joins your friend\'s game as player 2.' : '');
    $('start-btn').onclick = () => start(true);
    $('rom-again').onclick = romCard;
  }
  // the menu's CHANGE ROM SET: a picker, then the page again with it
  function pickRom() {
    const input = document.createElement('input');
    input.type = 'file';
    input.accept = '.zip,.7z';
    input.onchange = async () => {
      if (!input.files[0]) return;
      if (await takeRom(input.files[0])) M._web_restart();
      else toast($('rom-error').textContent, 8000);
    };
    input.click();
  }

  // ------------------------------------------------------------ sound: Web Audio, an AudioWorklet on shared rings
  let audio = null;
  async function audioInit() {
    const ctx = new AudioContext({ latencyHint: 'interactive' });
    await ctx.audioWorklet.addModule('audio-worklet.js');
    const out = new AudioWorkletNode(ctx, 'hotd-ring', { numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2] });
    out.connect(ctx.destination);
    audio = { ctx, out };
    const resume = () => { if (ctx.state !== 'running') ctx.resume().then(() => { if (ctx.state === 'running') $('toast').hidden = true; }); };
    for (const t of ['pointerdown', 'keydown', 'touchend']) addEventListener(t, resume, true);
    resume();
    setTimeout(() => { if (ctx.state !== 'running') toast('Click or press a key for sound.', 0); }, 1500);
  }
  const memory = () => M.wasmMemory;
  const heapU8 = () => new Uint8Array(memory().buffer);

  const mic = { state: 0, stream: null, src: null, node: null, failed: 0 };
  function micPermission() {   // 0 not asked, 1 asking, 2 granted, 3 refused
    if (mic.state === 0) {
      mic.state = 1;
      navigator.mediaDevices.getUserMedia({ audio: { echoCancellation: true, noiseSuppression: false, autoGainControl: false, channelCount: 1 } })
        .then((s) => { mic.stream = s; mic.state = 2; for (const t of s.getTracks()) t.onended = () => { mic.failed = 1; }; },
          () => { mic.state = 3; });
    }
    return mic.state;
  }
  function micStart(ptr, cap) {
    if (!mic.stream || !audio) return false;
    mic.failed = 0;
    mic.src = audio.ctx.createMediaStreamSource(mic.stream);
    mic.node = new AudioWorkletNode(audio.ctx, 'hotd-ring', { numberOfInputs: 1, numberOfOutputs: 1, processorOptions: { capture: true } });
    mic.node.port.postMessage({ cmd: 'ring', buffer: memory().buffer, ptr, cap, channels: 1 });
    mic.src.connect(mic.node);
    mic.node.connect(audio.ctx.destination);   // (pulled by the graph; it writes silence)
    return true;
  }
  function micStop() {
    if (mic.node) { mic.node.port.postMessage({ cmd: 'stop' }); mic.node.disconnect(); }
    if (mic.src) mic.src.disconnect();
    mic.node = mic.src = null;
  }

  // ------------------------------------------------------------ online play: datagrams over WebSockets to the bridge
  const socks = new Map();
  const utf8 = new TextDecoder(), toUtf8 = new TextEncoder();
  function udpOpen(id) {
    const s = { ws: null, q: [], open: false };
    socks.set(id, s);
    const failed = () => { if (socks.get(id) === s && M) M._web_udp_failed(id); };
    try { s.ws = new WebSocket(bridgeUrl()); } catch (e) { log('E online: no bridge at ' + bridgeUrl()); failed(); return; }
    s.ws.binaryType = 'arraybuffer';
    s.ws.onopen = () => { s.open = true; for (const m of s.q) s.ws.send(m); s.q = []; };
    s.ws.onmessage = (e) => {
      const b = new Uint8Array(e.data);
      if (b.length < 4 || b[0] !== 1) return;
      const port = (b[1] << 8) | b[2], hl = b[3];
      const host = b.subarray(4, 4 + hl), data = b.subarray(4 + hl);
      const p = M._malloc(data.length + hl + 1);
      const h = heapU8();
      h.set(data, p);
      h.set(host, p + data.length);
      h[p + data.length + hl] = 0;
      M._web_udp_deliver(id, p, data.length, p + data.length, port);
      M._free(p);
    };
    s.ws.onerror = s.ws.onclose = () => { if (!s.open) log('E online: the bridge (' + bridgeUrl() + ') did not answer'); failed(); };
  }
  function udpSend(id, ptr, len) {
    const msg = heapU8().slice(ptr, ptr + len);   // (a copy, outside the shared memory: WebSocket wants its own)
    M._free(ptr);
    const s = socks.get(id);
    if (!s) return;
    if (s.open) s.ws.send(msg);
    else if (s.q.length < 64) s.q.push(msg);
  }
  function udpClose(id) {
    const s = socks.get(id);
    socks.delete(id);
    if (s && s.ws) try { s.ws.close(); } catch (e) { /* closed */ }
  }

  // ------------------------------------------------------------ game pads: rumble, trigger rumble, a DualSense's triggers
  const padAt = (i) => (navigator.getGamepads ? navigator.getGamepads()[i] : null);
  const isDualSense = (g) => !!g && /054c.*(0ce6|0df2)|DualSense/i.test(g.id);
  const clamp01 = (v) => Math.max(0, Math.min(1, v));
  function padRumble(i, low, high, ms) {
    const g = padAt(i), a = g && g.vibrationActuator;
    if (!a) return;
    if (ms <= 0) { if (a.reset) a.reset().catch(() => {}); return; }
    a.playEffect('dual-rumble', { duration: ms, strongMagnitude: clamp01(low), weakMagnitude: clamp01(high) }).catch(() => {});
  }
  // flat.h: FLAT_TRIG_OFF 0, WEAPON 1, CLICK 2, BUZZ 3; the feels' zones in tenths of the pull
  const TRIG = { OFF: 0, WEAPON: 1, CLICK: 2, BUZZ: 3 };
  const ds = { dev: null, bt: false, seq: 0, right: null, left: null };
  function dsEffect(mode, right, amp) {
    const e = new Uint8Array(11);
    const weapon = (start, end, strength) => {   // resistance from start to a snap at end (Sony's "weapon" effect)
      const zones = (1 << start) | (1 << end);
      e[0] = 0x25; e[1] = zones & 255; e[2] = zones >> 8; e[3] = strength - 1;
    };
    if (mode === TRIG.WEAPON) weapon(3, 6, 7);                 // FLAT_GUN_START .3, FLAT_GUN_BREAK .6, strength .85
    else if (mode === TRIG.CLICK) weapon(2, 3, 2);             // FLAT_CLICK_START .2, FLAT_CLICK_BREAK .3, strength .3
    else if (mode === TRIG.BUZZ && amp > 0) {                  // a buzz from the give on
      const from = right ? 6 : 3, strength = (Math.max(1, Math.round(clamp01(amp) * 8)) - 1) & 7;
      let az = 0, active = 0;
      for (let z = from; z < 10; z++) { az |= strength << (3 * z); active |= 1 << z; }
      e[0] = 0x26; e[1] = active & 255; e[2] = (active >> 8) & 255;
      e[3] = az & 255; e[4] = (az >>> 8) & 255; e[5] = (az >>> 16) & 255; e[6] = (az >>> 24) & 255; e[9] = 40;
    } else e[0] = 0x05;                                        // off
    return e;
  }
  const CRC = (() => { const t = new Uint32Array(256); for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; t[n] = c >>> 0; } return t; })();
  const crc32 = (bytes) => { let c = 0xffffffff; for (const b of bytes) c = CRC[(c ^ b) & 255] ^ (c >>> 8); return (c ^ 0xffffffff) >>> 0; };
  function dsSend() {
    if (!ds.dev) return;
    const common = new Uint8Array(47);
    common[0] = 0x04 | 0x08;   // the right and left trigger effects are valid (nothing else changes)
    common.set(ds.right || dsEffect(TRIG.OFF, 1, 0), 10);
    common.set(ds.left || dsEffect(TRIG.OFF, 0, 0), 21);
    let id = 0x02, r = common;
    if (ds.bt) {   // Bluetooth: report 0x31, a sequence number and a CRC32 over 0xA2, the id and the rest
      id = 0x31;
      r = new Uint8Array(77);
      r[0] = (ds.seq++ & 15) << 4; r[1] = 0x10;
      r.set(common, 2);
      const c = crc32(Uint8Array.of(0xa2, 0x31, ...r.subarray(0, 73)));
      r[73] = c & 255; r[74] = (c >>> 8) & 255; r[75] = (c >>> 16) & 255; r[76] = (c >>> 24) & 255;
    }
    ds.dev.sendReport(id, r).catch((e) => { log('E DualSense: ' + e); });
  }
  // its gyroscope (the GAME tab's Pad gyro aim): the input report's three int16s at 15 (USB, report 1) or 16
  // (Bluetooth, report 0x31), x pitch (up +) and y yaw (left +) as SDL gives them on the other builds, about 16.4
  // a degree a second
  ds.gyro = [0, 0];
  function dsInput(e) {
    const at = e.reportId === 0x01 ? 15 : e.reportId === 0x31 ? 16 : -1;
    if (at < 0 || e.data.byteLength < at + 6) return;
    const k = Math.PI / 180 / 16.384;
    ds.gyro[0] = e.data.getInt16(at, true) * k;
    ds.gyro[1] = e.data.getInt16(at + 2, true) * k;
  }
  async function dsOpen(d) {
    if (!d) return;
    if (!d.opened) await d.open();
    if (ds.dev !== d) d.addEventListener('inputreport', dsInput);
    ds.dev = d;
    ds.bt = !d.collections.some((c) => (c.outputReports || []).some((r) => r.reportId === 0x02));
    log('DualSense: adaptive triggers on (' + (ds.bt ? 'Bluetooth' : 'USB') + ')');
    $('ds-connect').hidden = true;
    toast('DualSense triggers connected.');
  }
  const DS_FILTERS = [{ vendorId: 0x054c, productId: 0x0ce6 }, { vendorId: 0x054c, productId: 0x0df2 }];
  if (navigator.hid) {
    navigator.hid.getDevices().then((list) => dsOpen(list.find((d) => DS_FILTERS.some((f) => f.productId === d.productId)))).catch(() => {});
    navigator.hid.addEventListener('disconnect', (e) => { if (e.device === ds.dev) { ds.dev = null; log('DualSense: gone'); } });
    $('ds-connect').onclick = () => navigator.hid.requestDevice({ filters: DS_FILTERS }).then((l) => dsOpen(l[0])).catch(() => {});
  }
  function padTrigger(i, right, mode, amp, ms) {
    const g = padAt(i);
    if (ds.dev && isDualSense(g)) {
      ds[right ? 'right' : 'left'] = dsEffect(mode, right, amp);
      dsSend();
      return;
    }
    const a = g && g.vibrationActuator;
    if (mode !== TRIG.BUZZ || !a || !(a.effects || []).includes('trigger-rumble')) return;   // (Xbox pads' trigger motors)
    a.playEffect('trigger-rumble', { duration: ms, leftTrigger: right ? 0 : clamp01(amp), rightTrigger: right ? clamp01(amp) : 0 }).catch(() => {});
  }
  setInterval(() => {   // the button that connects a DualSense's triggers, while one is plugged in and not connected
    const any = navigator.getGamepads && [...navigator.getGamepads()].some(isDualSense);
    $('ds-connect').hidden = !(navigator.hid && any && !ds.dev && M && started);
  }, 1000);

  // ------------------------------------------------------------ a phone's gyroscope (the GAME tab's Gyro aim)
  let motion = null;
  function onMotion(e) {
    const r = e.rotationRate;
    if (!r || !motion) return;
    const x = (r.beta || 0) * Math.PI / 180, y = (r.gamma || 0) * Math.PI / 180;   // about the device's x and y axes
    const angle = (screen.orientation && screen.orientation.angle) || window.orientation || 0;
    switch (((Math.round(angle / 90) % 4) + 4) % 4) {   // the device's axes -> the screen's right and up
      case 1: motion.right = -y; motion.up = x; break;
      case 2: motion.right = -x; motion.up = -y; break;
      case 3: motion.right = y; motion.up = -x; break;
      default: motion.right = x; motion.up = y;
    }
  }
  function gyro(axis) {
    if (!motion) { motion = { right: 0, up: 0 }; addEventListener('devicemotion', onMotion); }
    return axis ? motion.up : motion.right;
  }
  function gyroOff() { if (motion) { removeEventListener('devicemotion', onMotion); motion = null; } }

  // ------------------------------------------------------------ crash reports
  const crash = { optPtr: 0, sent: false };
  function crashText(kind, code, message, stack) {
    const frames = [];
    for (const l of String(stack || '').split('\n')) {
      const m = /wasm-function\[(\d+)\]:0x([0-9a-f]+)/.exec(l);
      if (!m) continue;
      const name = (/at (?:[\w$.-]*\.wasm\.)?([^\s(]+) \(/.exec(l) || /^\s*([^@\s]+)@/.exec(l) || [])[1] || 'wasm-function[' + m[1] + ']';
      frames.push('  at hotdvr.wasm+0x' + m[2] + ' (' + name + ')');
    }
    return 'crash: ' + kind + ' (0x' + code.toString(16).padStart(8, '0') + ')\n' + String(message || '').slice(0, 2000) + '\n' +
      (BUILD.build_id ? 'build-id ' + BUILD.build_id + '\n' : '') + frames.slice(0, 64).join('\n') + '\n';
  }
  function report(text) {
    let on = 1;
    try { if (crash.optPtr) on = new Int32Array(memory().buffer)[crash.optPtr >> 2]; } catch (e) { /* the module's gone */ }
    if (!on) { log('crash: not reported (SYSTEM: Crash reports is off)'); return; }
    const ua = navigator.userAgent;
    const browser = (/(Edg|Firefox|Chrome|Version)\/(\d+)/.exec(ua) || []).slice(1).join(' ').replace('Version', 'Safari') || 'unknown';
    const body = JSON.stringify({
      schema: 1, platform: 'web', build_id: BUILD.build_id, running_build_id: BUILD.build_id,
      crash_time: new Date().toISOString().replace(/\.\d+Z$/, 'Z'),
      build_info: { app: 'hotdvr.wasm', version: BUILD.version, commit: BUILD.commit },
      device: { os: (navigator.userAgentData && navigator.userAgentData.platform) || navigator.platform || 'unknown', browser,
        cpus: String(navigator.hardwareConcurrency || 0), memory: String(navigator.deviceMemory || 0) },
      crash: text.slice(0, 16 * 1024), log: logLines.join('\n').slice(-48 * 1024),
    });
    const keep = () => store.set('hotd.pending-report', body);
    fetch(CFG.reports, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body })
      .then((r) => { log('crash report: ' + r.status); if (r.status >= 500 || r.status === 429 || r.status === 408) keep(); })
      .catch(keep);
  }
  function crashed(kind, code, message, stack) {
    if (crash.sent || !started) return;
    crash.sent = true;
    log('E crash: ' + message);
    // (a thread's trap: its worker sends its stack (pre.js), a moment before or after the page hears of it)
    setTimeout(() => report(crashText(kind, code, message, /wasm-function/.test(stack || '') ? stack : crash.workerStack || stack)), 300);
    fatal('The game stopped: ' + message + (crash.optPtr ? ' A crash report was sent, if Crash reports is on in the SYSTEM tab.' : ''));
  }
  function retryReport() {
    const body = store.get('hotd.pending-report');
    if (!body) return;
    store.set('hotd.pending-report', null);
    fetch(CFG.reports, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body }).catch(() => store.set('hotd.pending-report', body));
  }
  addEventListener('error', (e) => {
    const m = String(e.message || e.error || '');
    if (/RuntimeError|unreachable|memory access out of bounds|Aborted|worker sent an error/i.test(m))
      crashed('wasm trap', 1, m, e.error && e.error.stack);
  });
  addEventListener('unhandledrejection', (e) => {
    const r = e.reason, m = String(r && r.message || r);
    if (/RuntimeError|unreachable|memory access out of bounds|Aborted/i.test(m)) crashed('wasm trap', 1, m, r && r.stack);
  });

  // ------------------------------------------------------------ the hooks the module calls (Module.hotd*)
  let started = false;
  const hooks = {
    hotdAudioRate: () => (audio ? Math.round(audio.ctx.sampleRate) : 0),
    hotdAudioStart: (ptr, cap) => { if (audio) audio.out.port.postMessage({ cmd: 'ring', buffer: memory().buffer, ptr, cap, channels: 2 }); },
    hotdAudioStop: () => { if (audio) audio.out.port.postMessage({ cmd: 'stop' }); },
    hotdMicPermission: micPermission,
    hotdMicStart: micStart,
    hotdMicStop: micStop,
    hotdMicFailed: () => mic.failed,
    hotdBridgeUrl: bridgeUrl,
    hotdUdpOpen: udpOpen,
    hotdUdpSend: udpSend,
    hotdUdpClose: udpClose,
    hotdTouchFirst: () => matchMedia('(pointer: coarse)').matches,
    hotdFatal: fatal,
    hotdStarted: () => { started = true; afterStart(); },
    hotdFullscreen: (on) => {
      const el = document.fullscreenElement;
      if (on && !el && document.documentElement.requestFullscreen)
        document.documentElement.requestFullscreen({ navigationUI: 'hide' }).catch(() => M._web_fullscreen_changed(0));
      else if (!on && el) document.exitFullscreen().catch(() => {});
    },
    hotdCursor: (hide) => $('canvas').classList.toggle('nocursor', !!hide),
    hotdCrashSetup: (ptr) => { crash.optPtr = ptr; retryReport(); },
    hotdPickRom: pickRom,
    hotdPadFelt: (i) => (ds.dev && isDualSense(padAt(i)) ? 1 : 0),
    hotdPadGyro: (i, axis) => (ds.dev && isDualSense(padAt(i)) ? ds.gyro[axis] : 0),
    hotdPadRumble: padRumble,
    hotdPadTrigger: padTrigger,
    hotdGyro: gyro,
    hotdGyroOff: gyroOff,
    hotdReload: () => {   // online play begins or ends, a new ROM set: saved, then this page again, which starts at once
      session.set('hotd.autostart', '1');
      sync().then(() => location.reload());
    },
  };

  // ------------------------------------------------------------ after the start: invites, saving, leaving
  function afterStart() {
    $('canvas').focus();
    setInterval(sync, 5000);   // (settings, scores and online play's files kept as they change)
    document.addEventListener('visibilitychange', () => { M._web_visibility(document.hidden ? 1 : 0); if (document.hidden) sync(); });
    addEventListener('pagehide', () => { M._web_page_leaving(); sync(); });
    document.addEventListener('fullscreenchange', () => M._web_fullscreen_changed(document.fullscreenElement ? 1 : 0));
    $('canvas').addEventListener('contextmenu', (e) => e.preventDefault());
    const join = (qs.get('join') || '').toUpperCase();
    if (join && /^[A-Z0-9]{4}$/.test(join)) {   // a host's invite link: the ONLINE tab's JOIN WITH CODE, done for you
      const rest = new URLSearchParams(location.search);
      rest.delete('join');
      history.replaceState(null, '', location.pathname + (rest.toString() ? '?' + rest : ''));
      const p = M._malloc(8);
      heapU8().set(toUtf8.encode(join + '\0'), p);
      M._web_join_code(p);
      M._free(p);
      toast('Joining room ' + join + '…');
    }
    let shown = '';
    setInterval(() => {   // a room hosted here: its invite link, a click away
      const p = M._web_room_code();
      const code = p ? utf8.decode(heapU8().slice(p, p + 4)).replace(/\0.*$/, '') : '';
      if (code === shown) return;
      shown = code;
      const pill = $('invite') || Object.assign(document.createElement('button'), { id: 'invite', className: 'pill', type: 'button' });
      if (!pill.parentNode) { pill.style.top = 'auto'; pill.style.bottom = '12px'; document.body.appendChild(pill); }
      pill.hidden = !code;
      pill.textContent = 'Room ' + code + ' · copy invite link';
      pill.onclick = () => {
        const url = location.origin + location.pathname + '?join=' + code;
        (navigator.clipboard ? navigator.clipboard.writeText(url) : Promise.reject()).then(() => toast('Copied: ' + url), () => toast(url, 10000));
      };
    }, 2000);
    if (!bridgeUrl()) log('online: no bridge configured (config.js or ?bridge=): online play is off in this page');
  }

  // ------------------------------------------------------------ loading and starting
  async function start(gesture) {
    show(null);
    try { await audioInit(); } catch (e) { log('E sound: ' + e); }
    if (gesture && window.DeviceMotionEvent && DeviceMotionEvent.requestPermission && matchMedia('(pointer: coarse)').matches)
      DeviceMotionEvent.requestPermission().catch(() => {});   // (iPhone and iPad: the gyroscope, for Gyro aim)
    try { M.callMain([]); } catch (e) { if (e !== 'unwind' && !(e && e.name === 'ExitStatus')) fatal(String(e)); }
  }

  async function fetchWithProgress(url, bar) {
    const r = await fetch(url);
    if (!r.ok) throw new Error(url + ': ' + r.status);
    const total = Number(r.headers.get('Content-Length')) || 0;
    if (!r.body || !total) return new Uint8Array(await r.arrayBuffer());
    const reader = r.body.getReader();
    const out = new Uint8Array(total);
    let got = 0;
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      if (got + value.length > out.length) return new Uint8Array(await new Blob([out.subarray(0, got), value]).arrayBuffer());
      out.set(value, got);
      got += value.length;
      bar.style.width = Math.round(got / total * 100) + '%';
    }
    return got === total ? out : out.subarray(0, got);
  }
  function loadScript(src) {
    return new Promise((ok, no) => {
      const s = document.createElement('script');
      s.src = src;
      s.onload = ok;
      s.onerror = () => no(new Error('could not load ' + src));
      document.head.appendChild(s);
    });
  }

  async function boot() {
    const why = missing();
    if (why) { $('need-why').textContent = 'It needs ' + why + '.'; show('need'); return; }
    show('loading');
    try {
      const wasmName = CFG.module.replace(/\.js$/, '.wasm');
      const [, wasm] = await Promise.all([loadScript(CFG.module), fetchWithProgress(wasmName, $('bar'))]);
      $('loading-what').textContent = 'Starting…';
      M = await window.createHotd(Object.assign({
        noInitialRun: true,
        canvas: $('canvas'),
        wasmBinary: wasm,
        print: log,
        printErr: (line) => {
          if (!String(line).startsWith('hotd-worker-crash ')) return log(line);
          try {   // a thread's trap, with its stack (pre.js)
            const w = JSON.parse(String(line).slice(18));
            if (!crash.workerStack) crash.workerStack = w.stack;
            if (/RuntimeError|unreachable|memory access out of bounds|Aborted/i.test(w.message)) crashed('wasm trap', 1, w.message, w.stack);
          } catch (e) { log(line); }
        },
        onAbort: (what) => crashed('abort', 6, 'Aborted: ' + what, new Error().stack),
        preRun: [(mod) => {
          // ?crashtest=N on this machine's own page: FLAT_CRASH_TEST, a crash on purpose N seconds in (tests)
          const ct = Number(qs.get('crashtest'));
          if (ct > 0 && /^(localhost|127\.0\.0\.1)$/.test(location.hostname) && mod.ENV) mod.ENV.FLAT_CRASH_TEST = String(ct);
          mod.FS.mkdir('/data');
          mod.FS.mount(mod.IDBFS || mod.FS.filesystems.IDBFS, {}, '/data');
          mod.addRunDependency('idbfs');
          mod.FS.syncfs(true, (err) => { if (err) log('E files: ' + err); mod.removeRunDependency('idbfs'); });
        }],
      }, hooks));
      Object.assign(M, hooks);
    } catch (e) {
      fatal('The game could not load: ' + (e && e.message || e));
      return;
    }
    if (!romName()) { romCard(); return; }
    if (session.get('hotd.autostart') === '1') { session.set('hotd.autostart', null); start(false); return; }
    readyCard();
  }
  boot();
})();
