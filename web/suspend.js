// Safari has JSPI, with which WebAssembly can wait inside a call, only from
// version 27. Without it the two names stand for nothing, and the drawing
// thread returns to the browser wherever it would have waited: see
// ps2::can_suspend(). ?jspi=0 does the same to any browser, for trying it out.
if (typeof WebAssembly.Suspending !== 'function' || typeof WebAssembly.promising !== 'function' || (globalThis.location && /[?&]jspi=0(&|$)/.test(location.search))) {
  globalThis.ps2CannotSuspend = true;
  WebAssembly.Suspending = function (f) { return f; };
  WebAssembly.promising = (f) => f;
}
