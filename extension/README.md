# Browser extension (optional)

The plugin already sees OS media sessions. Some browsers expose
`navigator.mediaSession` metadata that never reaches SMTC/MPRIS (for example a
site that only implements the Media Session API in the page). This extension
forwards that metadata to the plugin through a native messaging host.

It is **optional**, **display-only**, and **local**:

- no network requests of its own, no analytics, no remote endpoint;
- no open TCP port; Chrome/Firefox native messaging uses stdin/stdout pipes;
- the only shared state is one small JSON file written by the host and read by
  the OBS plugin.

## How it works

```
page (MAIN world)          isolated content script        background worker
navigator.mediaSession --> window.postMessage ---------> chrome.runtime
                                                             |
                                                     native messaging
                                                             |
                                             playing-right-now-host
                                                             |
                          %LOCALAPPDATA%\playing-right-now\extension-state.json
                                                             |
                                                     OBS plugin (poll)
```

The MAIN-world script is required because `navigator.mediaSession` is only
visible to page code. It never sees extension APIs. The bridge validates
`event.source === window` and forwards only `source: "prn-media"` messages.

## Build loadable folders

Chrome and Firefox need `manifest.json` and sources in one directory:

```powershell
powershell -ExecutionPolicy Bypass -File tools\package-extension.ps1
```

```bash
tools/package-extension.sh
```

This produces `dist/extension-chrome/` and `dist/extension-firefox/`.

## Load in Chrome / Edge

1. Open `chrome://extensions` (or `edge://extensions`).
2. Enable **Developer mode**.
3. **Load unpacked** → `dist/extension-chrome`.
4. Copy the extension ID shown on the card.
5. Register the native host (the plugin must be installed first):

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\install-extension.ps1 `
       -Browser chrome -ExtensionId <id>
   ```

   For Edge use `-Browser edge -ExtensionId <id>` (Edge shows its own ID).

6. Restart the browser. Play media in a tab; the plugin's CLI output should
   show a `kind: "extension"` candidate:
   `playing-right-now-cli --watch`.

## Load in Firefox

1. Open `about:debugging#/runtime/this-firefox`.
2. **Load Temporary Add-on…** → `dist/extension-firefox/manifest.json`.
3. Register the host:

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\install-extension.ps1 -Browser firefox
   ```

   Linux/macOS: `tools/install-extension.sh firefox`.

Firefox loads temporary add-ons until restart. A permanent install requires
signing the package on addons.mozilla.org or setting
`xpinstall.signatures.required=false` in a Developer Edition build. The
extension is intentionally not bundled with the OBS plugin, because browser
policy and signing differ per store.

## Native messaging host

The host is built with the plugin (`playing-right-now-host`) and installed next
to it. Registration manifests are generated from
`extension/native-messaging/*.json.in`; the scripts only substitute the absolute
host path and the Chrome extension id.

Linux/macOS:

```bash
tools/install-extension.sh chrome <extension-id>
tools/install-extension.sh firefox
tools/install-extension.sh all <chrome-id> <edge-id>
```

The host writes the file on every message and writes `"status":"stopped"` when
the browser disconnects, so closing the browser clears the overlay.

## Privacy

The host stores only: title, artist, album, page category, artwork URL,
playback status, position, duration, browser name and the page's hostname
(used as the app id). It never stores page content, cookies, history or the
full URL path. Artwork `blob:` URLs are dropped because they are unreadable
outside the browser; `data:`, `http(s):` and `file:` URLs are kept.

The page category comes from the site's own metadata (YouTube publishes
`Music`, `Education`, … in English regardless of the UI language). It is the
most precise signal for music played on plain `youtube.com`, where the
hostname alone looks like a video site. Without the extension the plugin asks
YouTube whether the video is music (see the music filter in
[ARCHITECTURE.md](../docs/ARCHITECTURE.md)).

## Troubleshooting

| Symptom | Cause |
| --- | --- |
| No `extension` candidate in CLI | Host not registered, extension id mismatch, or no `navigator.mediaSession` metadata. Check the browser's extension errors page. |
| Candidate appears then disappears | State file is older than 6 s. The content script heartbeats every 4 s; a suspended worker or a closed tab clears it. |
| `A background page is not allowed...` | Wrong manifest folder: use the packaged `dist/extension-*`, not `extension/chrome` directly. |
| Firefox ignores the host | `about:debugging` temporary add-on + missing `%APPDATA%\Mozilla\NativeMessagingHosts\com.smokelweiss.playing_right_now.json`. |
| Artwork is blank | The site serves artwork as `blob:`; this is expected and documented. |
