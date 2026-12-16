# Known limitations

## All platforms

- **OBS Studio 33.0.0+ only.** The source relies on the private
  `browser_source` proc handler `javascript_event`; older OBS builds do not
  expose it in the same way.
- The overlay needs the OBS browser source (`obs-browser`) to be available.
  Without it the source renders an empty transparent frame and logs a warning.
- Binary releases are **unsigned**. Windows SmartScreen and macOS Gatekeeper
  will warn on first run.
- Only sources that publish a *system media session* (or a supported local
  web interface) are detected. A player that keeps metadata entirely private is
  invisible to the plugin.
- DRM-protected playback (Netflix and similar) usually publishes no metadata;
  this is enforced by the OS, not a plugin bug.
- Playback is display-only. There is no transport control, no seek, no volume.
- Audio fingerprinting is not part of v1. (Future opt-in would use
  Chromaprint + AcoustID with the user's own key, non-commercial only.)
- No telemetry, no crash reporting. The only outbound request is the optional
  YouTube check: when a browser session exposes no page category and the
  overlay is set to music only, the track title/artist is sent to
  `youtube.com/youtubei` to read the video's music type. A browser whose
  media-session title disagrees with its window caption sends the caption and
  the session length instead, to find that video's own title. No cookies or
  account data are involved (see Privacy in the README).
- Music-only classification of such a session needs HTTPS. Windows uses the
  built-in WinHTTP client; Linux and macOS builds have no TLS client, so those
  ambiguous browser tracks are hidden rather than guessed. Web music services
  that publish an album (YouTube Music, Spotify Web) still count without a
  request, and the browser extension supplies the page category directly.

## Windows

- SMTC exposes the "primary" session per app. Two simultaneous tabs in the same
  browser are not distinguishable; the browser's last focused session wins.
- Firefox and LibreWolf pin the media-session title to the first video of a tab
  while the tab moves on to another one: the artist, the length and the position
  follow, the title does not. The plugin therefore compares the session with the
  browser's window caption, which names the active tab, and asks YouTube for that
  video by page title and session length before it replaces the title. The
  caption is plain visible window text - no page content is read and no
  extension is involved. Only the active tab can be identified this way, so
  music playing in a background tab of a browser whose active tab is another
  media page may still be shown with that page's title.
- Some apps (older Electron builds, portable players) never register with SMTC.
  Use an HTTP adapter or the browser extension.
- Audio level comes from Core Audio peak meters; it is sampled, not continuous,
  so very short sounds may be missed by the selector.
- Windows 10 versions older than 1809 lack the SMTC API used here.

## Linux

- MPRIS gives no audio level: the selector relies on playback state, so two
  playing players are resolved by hysteresis rather than audibility.
- Flatpak/Snap players appear normally, but their artwork may be a
  sandbox-relative URL that the overlay cannot load.
- PipeWire and PulseAudio both work; the backend does not touch audio APIs at
  all.

## macOS (preview)

- Depends on MediaRemote through a helper process, which Apple can break.
- The AppleScript fallback covers only Spotify and Music.
- No notarization; the plugin is unsigned.

## Themes

- Themes run in the OBS browser source sandbox: no Node.js, no bundler, no
  network access to remote assets.
- The browser source is recreated when its URL changes; state is re-published
  by the plugin, but a theme cannot persist data across reloads.
