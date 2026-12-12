/*
 * Playing Right Now — content script running in the page's MAIN world.
 *
 * navigator.mediaSession is only visible to page scripts, so this script reads
 * it and relays changes to the isolated bridge script via window.postMessage.
 * It never talks to the extension APIs directly.
 */
(function () {
  "use strict";

  if (window.__prnMediaProbe) return;
  window.__prnMediaProbe = true;

  var INTERVAL_MS = 1000;
  var HEARTBEAT_MS = 4000;
  var lastPayload = "";
  var lastSentAt = 0;

  function biggestArtwork(list) {
    if (!list || !list.length) return "";
    var best = "";
    var bestArea = -1;
    for (var i = 0; i < list.length; i++) {
      var item = list[i];
      if (!item || !item.src) continue;
      var area = 0;
      var sizes = String(item.sizes || "");
      var m = sizes.match(/(\d+)x(\d+)/);
      if (m) area = parseInt(m[1], 10) * parseInt(m[2], 10);
      if (area > bestArea) {
        bestArea = area;
        best = item.src;
      }
    }
    return best;
  }

  function playingElement() {
    var nodes = document.querySelectorAll("video, audio");
    var fallback = null;
    for (var i = 0; i < nodes.length; i++) {
      var el = nodes[i];
      if (!fallback) fallback = el;
      if (!el.paused && !el.ended && el.currentTime > 0) return el;
    }
    return fallback;
  }

  // YouTube publishes the video category in the page metadata in English
  // ("Music", "Education", …) even when the UI is localized. That is how a
  // song played on plain youtube.com can be told apart from a regular video;
  // music.youtube.com does not need it but reports it too.
  function pageCategory() {
    var meta = document.querySelector('meta[itemprop="genre"]');
    if (meta && meta.content)
      return String(meta.content);
    try {
      var response = window.ytInitialPlayerResponse;
      var micro = response && response.microformat &&
                  response.microformat.playerMicroformatRenderer;
      if (micro && micro.category)
        return String(micro.category);
    } catch (e) {
      // Not a YouTube page, or the player response is not ready yet.
    }
    return "";
  }

  function readState() {
    var session = navigator.mediaSession;
    var metadata = session && session.metadata;
    if (!metadata || !metadata.title) return null;

    var el = playingElement();
    var status = "playing";
    if (session && session.playbackState === "paused") {
      status = "paused";
    } else if (el && el.paused) {
      status = "paused";
    }

    return {
      title: String(metadata.title || ""),
      artist: String(metadata.artist || ""),
      album: String(metadata.album || ""),
      category: pageCategory(),
      artwork: biggestArtwork(metadata.artwork),
      status: status,
      positionMs: el && isFinite(el.currentTime) ? Math.round(el.currentTime * 1000) : 0,
      durationMs: el && isFinite(el.duration) ? Math.round(el.duration * 1000) : 0
    };
  }

  function tick() {
    var state = readState();
    var payload = state ? JSON.stringify(state) : "";
    var now = Date.now();
    // Re-send even an unchanged state periodically: the background worker may
    // have been suspended, and the plugin treats old samples as stale.
    if (payload === lastPayload && now - lastSentAt < HEARTBEAT_MS) return;
    lastPayload = payload;
    lastSentAt = now;
    window.postMessage({ source: "prn-media", state: state }, "*");
  }

  tick();
  setInterval(tick, INTERVAL_MS);
  document.addEventListener("visibilitychange", tick, true);
})();
