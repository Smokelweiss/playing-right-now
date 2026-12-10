/*
 * Playing Right Now — isolated content script bridge.
 * Relays MAIN-world media state to the background worker.
 */
(function () {
  "use strict";

  window.addEventListener("message", function (event) {
    if (event.source !== window || !event.data) return;
    if (event.data.source !== "prn-media") return;
    try {
      chrome.runtime.sendMessage({ type: "prn:update", state: event.data.state },
        function () { void chrome.runtime.lastError; });
    } catch (e) {
      // Extension context invalidated (reload/update); the next page load
      // reconnects automatically.
    }
  });
})();
