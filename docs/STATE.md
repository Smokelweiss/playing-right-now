# Overlay state contract

The plugin drives an OBS `browser_source`. The theme page receives data as DOM
events on `window`; nothing is polled from JavaScript.

Two events exist:

| Event | When | `event.detail` |
| --- | --- | --- |
| `obsNowPlayingUpdate` | track, position or state changed | object, see below |
| `obsNowPlayingClear` | playback stopped or nothing detected | `{}` |

`detail` is a plain object. The plugin JSON-encodes the state, obs-browser
parses it and assigns it to `detail`, so themes must never `JSON.parse` the
payload.

```js
window.addEventListener("obsNowPlayingUpdate", (event) => {
  const data = event.detail;          // already an object
  console.log(data.artist, data.title);
});
window.addEventListener("obsNowPlayingClear", () => hideOverlay());
```

Events fire in addition to the initial page load; a theme that shows the overlay
too early will flicker. Start hidden and reveal on the first `Update` event.

## Fields

Always present:

| Field | Type | Meaning |
| --- | --- | --- |
| `v` | number | Contract version. Currently `1`. |
| `sourceId` | string | Stable id of the source, e.g. `smtc:Spotify.exe`. |
| `appId` | string | Platform identifier (AUMID, MPRIS bus name, bundle id). |
| `appName` | string | Human-readable app name, may be empty. |
| `kind` | string | `smtc`, `mpris`, `mediaremote`, `adapter`, `extension`. |
| `status` | string | `playing`, `paused`, `stopped` or `none`. |
| `playing` | bool | Convenience flag, true only for `playing`. |
| `title` | string | Track title, never empty for a valid state. |
| `artist` | string | Artist or author, may be empty. |
| `positionMs` | number | Current position in milliseconds, `>= 0`. |
| `durationMs` | number | Total duration in milliseconds, `0` if unknown. |
| `updatedAtMs` | number | Monotonic timestamp of the last sample. |
| `options` | object | Field visibility and card placement from source properties. |

Conditional:

| Field | Type | Present when |
| --- | --- | --- |
| `album` | string | Album is known and `options.album` is true. |
| `artwork` | string | Artwork is known and `options.artwork` is true. |

`options` shape: `{ artwork, album, source, status, progress, fadeMs, anchor }`.
The five visibility fields are booleans; `fadeMs` is the theme's hide-fade
duration in milliseconds (0 = instant); `anchor` is one of `top-left`, `top`,
`top-right`, `left`, `center`, `right`, `bottom-left`, `bottom`,
`bottom-right` and tells the theme where to place the card inside the source
box (`center` by default). The plugin omits fields that are switched off, but
themes should still respect `options` when deciding layout.

`artwork` can be any value usable as an `<img src>`: a `data:` URI on Windows and
macOS, or a `file://`/`http(s)` URL on Linux where MPRIS players publish art
URLs. Themes must not assume base64.

Position advances between events; the plugin receives samples roughly every
`poll_interval` milliseconds (default 200). Themes interpolate with
`performance.now()` as the `default` theme does.

## Artwork size

`artwork_width`/`artwork_height` may stay zero: Windows SMTC does not expose the
bitmap size, and the overlay contract does not carry these fields anyway. Themes
should use `object-fit: cover` and fixed boxes.

## Clearing

`obsNowPlayingClear` is sent once when a source disappears; repeated updates are
not sent while nothing plays. The browser source may be reloaded by OBS when it
becomes active again; the plugin stores the last payload and re-publishes it on
activation, so themes do not need to cache state across reloads.

While media plays the plugin re-sends the payload every two seconds even if
nothing changed. Themes use that heartbeat as a staleness watchdog: if no
update arrives for ~6 s, the card must hide itself, because a missed clear
must never leave a stale widget on stream. The hide transition uses
`options.fadeMs`.
