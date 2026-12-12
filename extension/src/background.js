/*
 * Playing Right Now — extension background worker.
 *
 * Keeps the newest media session reported by content scripts and forwards it to
 * the native messaging host. The host writes a state file that the OBS plugin
 * polls; the browser never talks to OBS directly and nothing leaves the machine.
 */
(function () {
  "use strict";

  var NATIVE_HOST = "com.smokelweiss.playing_right_now";
  var STALE_MS = 12000;
  var HEARTBEAT_MS = 4000;

  var states = Object.create(null); // tabId -> state
  var port = null;

  function browserName() {
    var ua = navigator.userAgent || "";
    if (ua.indexOf("Edg/") >= 0) return "Microsoft Edge";
    if (ua.indexOf("OPR/") >= 0) return "Opera";
    if (ua.indexOf("Firefox/") >= 0) return "Firefox";
    if (ua.indexOf("Chrome/") >= 0) return "Chrome";
    return "Browser";
  }

  function siteOf(url) {
    try {
      var parsed = new URL(url);
      return parsed.hostname || "";
    } catch (e) {
      return "";
    }
  }

  function ensurePort() {
    if (port) return port;
    try {
      port = chrome.runtime.connectNative(NATIVE_HOST);
      port.onDisconnect.addListener(function () {
        // Host not installed or browser shutting down. A later update retries.
        void chrome.runtime.lastError;
        port = null;
      });
    } catch (e) {
      port = null;
    }
    return port;
  }

  function send(payload) {
    var p = ensurePort();
    if (!p) return;
    try {
      p.postMessage(payload);
    } catch (e) {
      port = null;
    }
  }

  function newestState() {
    var now = Date.now();
    var playing = null;
    var recent = null;
    for (var key in states) {
      var st = states[key];
      if (!st.title && !st.artist) continue;
      if (now - st.updatedAtMs > STALE_MS) continue;
      if (st.status === "playing") {
        if (!playing || st.updatedAtMs > playing.updatedAtMs) playing = st;
      }
      if (!recent || st.updatedAtMs > recent.updatedAtMs) recent = st;
    }
    return playing || recent;
  }

  function publish() {
    var st = newestState();
    if (!st) {
      send({ type: "prn:update", browser: browserName(), site: "", state: null });
      return;
    }
    send({
      type: "prn:update",
      browser: browserName(),
      site: st.site || "",
      state: {
        title: st.title,
        artist: st.artist,
        album: st.album,
        category: st.category,
        artwork: st.artwork,
        status: st.status,
        positionMs: st.positionMs,
        durationMs: st.durationMs
      }
    });
  }

  chrome.runtime.onMessage.addListener(function (message, sender, sendResponse) {
    if (!message || message.type !== "prn:update")
      return;
    var tabId = sender.tab && sender.tab.id;
    if (tabId === undefined || tabId === null) {
      sendResponse({ ok: false });
      return;
    }

    if (!message.state || (!message.state.title && !message.state.artist)) {
      delete states[tabId];
    } else {
      var state = {};
      for (var key in message.state) state[key] = message.state[key];
      state.updatedAtMs = Date.now();
      state.site = siteOf(sender.tab.url || "");
      states[tabId] = state;
    }
    publish();
    sendResponse({ ok: true });
  });

  if (chrome.tabs && chrome.tabs.onRemoved) {
    chrome.tabs.onRemoved.addListener(function (tabId) {
      delete states[tabId];
      publish();
    });
  }

  // Refresh timestamps while the worker is alive so stale tab states expire.
  setInterval(publish, HEARTBEAT_MS);
})();
