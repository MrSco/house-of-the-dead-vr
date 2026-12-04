// Prepended to hotdvr.js (cmake/flat_web.cmake: --pre-js), so it runs in the page and in every thread's worker. A
// thread that traps (the game, sound, online play) reaches the page only as an error without its stack, so the
// worker writes its stack first, through err(): a thread's err() lines go to the page's printErr, where app.js takes
// this one for the crash report's frames.
if (typeof ENVIRONMENT_IS_PTHREAD !== 'undefined' && ENVIRONMENT_IS_PTHREAD) {
  self.addEventListener('error', (e) => {
    try {
      err('hotd-worker-crash ' + JSON.stringify({ message: String(e.message || ''), stack: String((e.error && e.error.stack) || '') }));
    } catch (x) { /* the page is gone */ }
  });
}
