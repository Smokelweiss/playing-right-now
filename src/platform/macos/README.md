# macOS backend (preview)

Implementation: `src/platform/macos/macos_source.cpp`.

Primary path: the BSD-3-Clause **MediaRemoteAdapter** helper
([ungive/mediaremote-adapter](https://github.com/ungive/mediaremote-adapter)).
The plugin launches the adapter as a child process and reads one JSON object per
line describing the current now-playing item, including artwork bytes which are
embedded as a `data:` URI.

Fallback: when the adapter binary or framework is missing, the backend uses
`osascript` to query **Spotify** and **Music** (Apple Music) for track, artist,
album, position, duration and artwork location. Fields are separated by `~|~`
in the script output and parsed defensively.

Status: **preview**.

- The code is compiled in CI on macOS.
- Runtime behaviour is not verified on real hardware yet.
- MediaRemote is a private framework; Apple may change or restrict it at any
  time. The adapter is not bundled in this repository's releases — install it
  separately and point `PRN_MEDIAREMOTE_ADAPTER` at its executable if it is not
  in the default location.

Default lookup order:

1. `PRN_MEDIAREMOTE_ADAPTER` environment variable.
2. `<plugin data>/mediaremote-adapter/mediaremote-adapter` (bundled layout used
   by some distributions).
3. The AppleScript fallback.

Known gaps:

- AppleScript polling costs more CPU than the adapter; the plugin keeps the
  configured poll interval but each query spawns a process.
- Safari and browsers do not publish to MediaRemote unless the page uses the
  Media Session API and reports to the system.
