(function () {
  "use strict";
  var listeners = new Set();
  window.chrome = window.chrome || {};
  var webview = window.chrome.webview || {};
  webview.postMessage = function (obj) {
    try {
      var text = typeof obj === "string" ? obj : JSON.stringify(obj);
      if (window.AsWainBridge && window.AsWainBridge.postMessage) {
        window.AsWainBridge.postMessage(text);
      }
    } catch (e) {
      console.error("aswain bridge postMessage failed", e);
    }
  };
  webview.addEventListener = function (type, cb) {
    if (type === "message" && typeof cb === "function") listeners.add(cb);
  };
  webview.removeEventListener = function (type, cb) {
    if (type === "message") listeners.delete(cb);
  };
  window.chrome.webview = webview;
  window.__aswainEmit = function (msg) {
    var ev = { data: msg };
    listeners.forEach(function (cb) {
      try {
        cb(ev);
      } catch (e) {
        console.error("aswain listener error", e);
      }
    });
  };
})();
