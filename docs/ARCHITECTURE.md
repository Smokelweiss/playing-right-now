# Architecture

```
OBS source "playing_right_now"
  ├── DetectionService (platform backend)          background thread
  │     ├── Windows: SMTC + Core Audio
  │     ├── Linux:   MPRIS over D-Bus
  │     └── macOS:   MediaRemoteAdapter child / AppleScript
  ├── HTTP adapters (VLC, MPC-HC, Beefweb)         own background thread
  ├── Selector (pure logic, per-source)
  └── private browser_source  ← javascript_event ← JSON state
```

## Threading

- **OBS render/UI thread** only creates/destroys the source and handles
  properties. It never waits for a player.
- **Worker thread** (one per source) polls `DetectionService::poll()`, runs the
  source filter and selector, and publishes at most one event per changed state.
  Poll interval defaults to 200 ms and is configurable (50–2000 ms).
- **Platform thread** inside the backend. Windows SMTC runs in an MTA worker
  with a 500 ms refresh; Linux uses a private GDBus connection; macOS reads a
  child process' stdout.
- **Adapter thread** probes localhost endpoints every 1500 ms with a 250 ms
  timeout. A hung or hostile local server cannot stall the overlay.

The event contract between the selector and the overlay is documented in
[STATE.md](STATE.md). Publishing uses the obs-browser proc handler:

```cpp
calldata_set_string(&cd, "eventName", "obsNowPlayingUpdate");
calldata_set_string(&cd, "jsonString", json.c_str());
proc_handler_call(browser_proc_handler, "javascript_event", &cd);
```

obs-browser parses `jsonString` and dispatches it as `detail` of a DOM
`CustomEvent`. That is why the plugin links only libobs and never Qt.

The overlay browser is a private `browser_source`, so OBS never marks it as
showing on its own. obs-browser then tells CEF `WasHidden(true)`, which stops
windowless rendering and leaves the canvas blank. The plugin therefore holds a
showing reference (`obs_source_inc_showing`) for as long as it owns the browser
and releases it in `destroy()`. It also republishes the current state every two
seconds so a page that finishes loading (or reloads) after the first publish
still receives it.

## Windows: SMTC + Core Audio

`Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager`
enumerates per-app media sessions. For each session the backend reads playback
info (status, position, rate), the media properties (title, artist, album,
track numbers, genres, thumbnail) and the owning process id.

SMTC alone cannot tell whether an app is *audible*: several apps may have a
session. Core Audio (`IAudioSessionManager2` →
`IAudioSessionEnumerator` → `IAudioSessionControl2::GetProcessId` +
`IAudioMeterInformation::GetPeakValue`) provides the audio level per process. It
is exposed as `audio_level` (0–100) and fed into the selector score.

Windows can report several sessions for one AUMID (two windows or profiles of
the same browser) and exposes no per-session id or order. The worker keeps one
candidate per app: playing wins over paused; a session that publishes a real
timeline (`durationMs > 0`) wins over one that does not, because a live stream
or an ad reports `0/0` and would otherwise blank the progress bar while a real
track plays; on equal rank the session that started playing last wins; if both
are still tied the session that is already on screen is kept, so the overlay
never flips between two equally plausible windows from one poll to the next.
Core Audio cannot separate the sessions either: it reports levels per process,
so the app level is the loudest process sharing that AUMID (otherwise a silent
profile would mask the playing one). Position estimates and cached covers are
keyed by app *and* track (`core/timeline.hpp`, `smtc_source.cpp`): with a single
key per app id, every refresh of one tab evicted the other tab's entry, which
froze and rewound the bar.

The two sides name an app differently: SMTC reports an AppUserModelID, Core
Audio reports a process id and its executable name. Browsers report an opaque
AUMID (Firefox and LibreWolf both do), so a name comparison never attaches their
audio level. The session is therefore joined by process: the owner's
`GetApplicationUserModelId`, or the `PKEY_AppUserModel_ID` of its first window
when the process has none (Firefox and LibreWolf answer
`APPMODEL_ERROR_NO_APPLICATION`), is compared with the SMTC id. The executable
name remains a fallback for apps whose SMTC id is the image name. A process owns
one session per render endpoint, so the sessions are merged per process and the
highest peak wins; reading the first session reported silence whenever the
inactive endpoint was enumerated first.

Thumbnails are read as a stream and embedded as `data:<mime>;base64,…`, so the
overlay needs no second request. Streaming order matters: `DataReader.ReadBuffer`
on a reader that was never filled throws `E_BOUNDS` (`0x8000000B`), which silently
dropped every cover; the backend now calls `LoadAsync` until the whole stream is
loaded and only then reads the buffer. Since that costs a stream copy plus a
base64 encode, the bitmap is cached per track and re-read only when the track
metadata changes; a player that has published no bitmap yet is retried every
four seconds.

Players publish their timeline in coarse steps: Spotify rewrites the position
about once a second, browsers only when playback starts, pauses or seeks. The
raw value is therefore never forwarded as-is. `core/timeline.hpp` keeps a
free-running estimate per session and track: it starts at the player's sample,
advances with a monotonic clock while the player is playing, absorbs a late
sample forward, follows a real seek (the published position changed by more than
three seconds), and keeps the last known duration when a player drops it. A
repeated old sample, or `0/0` reported mid-track, never rewinds or blanks the
bar. Anything not refreshed for ten minutes is forgotten, so a session that
briefly disappears from `GetSessions()` keeps its estimate.

Opt-in tracing: set `PRN_TRACE=1` in the OBS environment to get per-session
diagnostics on stderr.

## Linux: MPRIS over D-Bus

The backend opens its own GDBus connection, lists `org.mpris.MediaPlayer2.*`
names, and reads `Metadata`, `PlaybackStatus`, `Position`, `Rate`. Artwork comes
from `mpris:artUrl`. Players whose proxy fails three consecutive times are
blacklisted until they reappear on the bus.

D-Bus calls use short timeouts and run on the backend thread, never on OBS'
thread.

## macOS: preview

The primary path is the BSD-3-Clause `MediaRemoteAdapter` helper
([ungive/mediaremote-adapter](https://github.com/ungive/mediaremote-adapter)):
the plugin starts it and reads one JSON object per line. If the helper is absent,
a minimal AppleScript fallback queries Spotify and Music and emits the same
fields separated by `~|~`.

macOS is **preview**: it is built in CI, but runtime behaviour is not verified on
real hardware yet.

## Selector

Candidates are scored:

| Signal | Score |
| --- | --- |
| `playing` | +3 |
| `paused` | +1 |
| audio level > 8 | up to +8 (graded, `min(8, level/12)`) |
| metadata newer than 15 s | +1 |
| pinned source | wins unconditionally |
| ignored source (`!id`) | excluded |

Switching rules:

- Only sources that are actually playing take part in scoring. A paused source
  is never a candidate; it only survives through the grace window below.
- A challenger must lead the current source by `lead_margin` (2) for
  `switch_hold_ms` (1500 ms) before it takes over. A paused current source can
  always be challenged by something that starts playing.
- When the current source pauses, it is kept for `pause_grace_ms` (3 s) so a
  short pause does not hide the overlay and a same-tab track switch (the old
  video pauses, the new media session arrives about 2.7 s later) does not
  blink the overlay off and on. A track paused at its very end
  (`positionMs >= durationMs - 1000`) counts as finished and skips this grace.
  The grace is measured from the last poll in which the source still played,
  so the effective hold after a pause is `pause_grace_ms` minus one poll.
- When it stops (or a non-playing source disappears), the overlay clears after
  `stop_grace_ms` (0.8 s). If a browser removes its session while the published
  track was still playing (the page navigates between tracks), the worker keeps
  the frame for up to `pause_grace_ms` from the last playing poll instead of
  hiding it at 0.8 s and showing it again when the next page installs its
  session. A session that is still reported (paused or stopped), a non-browser
  source, or a filter/content change hides immediately.
- A browser can expose the media session of another paused tab under the same
  AUMID. A paused candidate whose title differs from the frame on screen is
  never published over it; the overlay either updates to a playing track or
  hides when the grace ends. A browser-source reload that lands in that window
  still gets the frame on screen republished.
- Changing the app filter or the content type drops the selector at once only
  when the new settings reject the source on screen; a source they still allow
  keeps its pause grace and switch hysteresis.
- No playable candidates → `obsNowPlayingClear`.

The selector is pure logic with an injected clock, covered by unit tests.

## Source filter

`source_filter` is a comma-separated, case-insensitive list matched against
`app_name`, `app_id` and `source_id`:

- A pattern without `*`/`?` matches as a substring: `vlc` matches `vlc.exe`.
- A pattern with `*`/`?` matches the whole field: `*spotify*`, `firefox*`.
- Empty list means "all sources".

Implementation: `src/core/filter.cpp`, unit tested.

## Music filter

`content=music` (the default) keeps the overlay to music. SMTC/MPRIS give no
page URL, so browser sessions are the only ambiguous class:

- Non-browser apps (Spotify, VLC, foobar2000, …) count unless Windows reports
  their stream as `video`/`image`.
- An extension session carries the page hostname (`web_host`) and, when the
  site publishes one, the page category. Music services
  (`music.youtube.com`, `open.spotify.com`, SoundCloud, …) count.
- Otherwise the category decides: YouTube's page metadata carries `Music`,
  `Education`, `Entertainment`, … in English regardless of the UI language,
  so music on plain `youtube.com` counts and everything else does not.
- Without a category (or without any page URL at all, the usual
  Firefox/LibreWolf case), a plain `youtube.com` session is looked up on
  YouTube: the plugin searches youtube.com by the playing title and artist
  (track length is not compared; SMTC and YouTube disagree on it too often).
  If the artist-qualified query returns no match — some artist names make
  YouTube answer with an age-confirmation page instead of results — the same
  search is repeated with the title alone. A search result with the `MUSIC`
  thumbnail badge is accepted immediately;
  otherwise the YouTube Music player response is read (`musicVideoType`: `ATV`,
  `OMV` and `UGC` are music, podcast episodes are not). When nothing compares
  equal, a long title may still match on shared words: at least four playing
  words, the same first two words, at least 70% of the words shared and at
  most three words of length difference. This covers uploads whose page title
  says "(full EP, 2021)" while the search answer says "(Album, 2021)". The
  player response still decides, so the fallback can only accept a music
  video. Album metadata marks
  web music services directly. A failed or inconclusive lookup hides the track
  rather than guessing; results are cached per track. Only transport failures
  (HTTP error, timeout) back off and eventually pause all lookups for a while;
  an answer of "no confident match" is retried later but never blocks other
  tracks. Unknown non-YouTube
  hosts without a category are not music.
- The lookup is the only outbound network request in the music filter. It
  sends the track title/artist to YouTube and no cookies, account data or
  browsing history. Extension sessions that report the page host/category are
  classified locally without a request. On Windows the request tries a local
  SOCKS5 proxy first when one answers on loopback (NymVPN's geo-exclusion
  proxy on 1081, Tor on 9050, otherwise 1080), through a short-lived CONNECT
  relay because WinHTTP cannot speak SOCKS5. This keeps lookups working when
  a VPN split tunnel excludes the process and takes its route to YouTube away,
  while the VPN's own proxy stays reachable over loopback. Without such a
  proxy, or when it fails, the request honours the system proxy and is then
  retried once over a direct connection, because automatic proxy discovery is
  the usual reason a request that works from a standalone process times out
  inside a host process. The failure log names the HTTP step, the WinHttp error
  and the time spent.
- On Windows the lookup normally runs in a bundled helper process
  (`playing-right-now-lookup.exe`, installed next to the plugin), not inside
  OBS. VPN split tunnels exclude applications by image path and mark the
  processes they start as excluded too, so a streamer who excludes
  `obs64.exe` also excludes a helper started by OBS; the loopback SOCKS5
  relay above is what keeps that helper online. The plugin writes the title
  and artist to the helper's stdin, reads one verdict line
  (`music`/`not-music`/`unknown`), one optional diagnostic line and, for
  `unknown`, an optional `transport` marker that separates a network failure
  from a title that simply did not match; it falls
  back to the in-process lookup when the helper is missing or answers nothing.
  The helper never delegates again, so there is no process chain.
- Mozilla-derived browsers (Firefox, LibreWolf, Waterfox) register opaque
  AUMIDs instead of names; they are recognized explicitly, otherwise an
  "unknown app" would be treated as a music player and let every video through.

The extension and SMTC usually report the same track; the system session wins
(artwork, audio level) and inherits `web_host`/category, so the exact page
signal is not lost during deduplication.

`content=all` disables the filter. Implementation: `src/core/music_filter.cpp`,
unit tested.

## Overlay options

Source properties: theme (dropdown filled from `data/themes`), widget size,
content (music/all), app preset, refresh rate, hide animation, show artwork,
show album, show source app, show status, show progress. There are no free-text
fields. Options are re-read on `update()` and the next payload is re-published
(`republish` flag), so toggling does not require the player to change track.

The private browser is fixed to the widget size (`480×120`, `640×180`,
`960×270`), and the source reports the same bounds. The page is therefore the
widget: themes centre their content instead of anchoring it to a screen corner,
and the scene item can be dragged anywhere. Changing the size updates the
browser source in place.

Titles are cleaned before they reach the overlay. Web players repeat the
artist in both SMTC fields (`Artist - Title` with artist `Artist`), so a
leading `Artist - ` is removed when the rest is still a title. Players also
rewrite their media title while a page loads (`(Official Video) (4K Remaster)`
becomes `(Official Music Video)`); such a rewrite is recognisably the same
song, so the title that is already on screen is kept instead of treating it
as a new track. Without that, the lookup ran again and the theme restarted
its entry animation.

Publishing is change-driven: only the visible identity (source, status, title,
artist, album, artwork, options) counts as a change. `positionMs` and
`updatedAtMs` change on every poll and are excluded, otherwise the browser
would receive an event every 100 ms, restarting theme animations. A heartbeat
re-sends the full payload every 2 s so progress stays current and a reloaded
page recovers. The exact `positionMs` between heartbeats is interpolated by
the theme, and the theme uses the same rules as `core/timeline.hpp`: a sample
that is behind the running estimate by less than three seconds is ignored, so a
heartbeat can never make the bar jump backwards.

## Overlay diagnostics

The worker writes a transition-only timeline to the OBS log with the
`[prn-trace]` prefix and a `+Nms` worker clock. Each line covers one step of the
chain: the candidate the platform reported (`candidate +`, `status`, `audio`,
`music`), the lookup and its duration, the selector decision, and the overlay
event sent to the browser (`overlay: show`/`update`/`hide`, including the
configured fade). Nothing is written while the state is unchanged, so a few
seconds of silence followed by a line is itself a delay measurement. The log
line timestamp plus the fade value gives the moment the widget finishes
appearing or disappearing. Compare it with the `status Playing -> Paused` line
to see how quickly a real play/pause reaches the overlay.

## HTTP adapters

See [ADAPTERS.md](ADAPTERS.md). They are composite: the platform backend stays
primary, adapters append candidates. Duplicate title+artist pairs from an
adapter and a system session are deduplicated in favour of the system session
(it has artwork and audio level).

## Extension (optional)

A browser extension can report `navigator.mediaSession` metadata for browsers
whose session never reaches the OS. It speaks Chrome native messaging to a local
host; the host writes a small JSON file that the plugin polls. No socket is
opened and no data leaves the machine. See `extension/README.md`.

## Dependencies

- libobs (headers + import library) only.
- Windows SDK (`winhttp`, `ws2_32`, `windowsapp`, `ole32`, `oleaut32`, `uuid`).
- Linux: GIO (`gio-2.0`, GDBus), pulled through pkg-config.
- macOS: Foundation / CoreAudio / AudioToolbox frameworks.
- No Qt, no obs-frontend-api, no JSON library, no HTTP library.
