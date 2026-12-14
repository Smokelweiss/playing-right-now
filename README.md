# Playing Right Now

Native OBS Studio plugin that shows what is playing **right now** — automatically.
No player selection, no API keys, no accounts, no telemetry.

The plugin detects the media session of the operating system, renders a
transparent overlay from an HTML theme and exposes the track metadata to that
theme. Works with Spotify, Apple Music, browsers, VLC, foobar2000, MPC-HC and
anything else that publishes a system media session.

- **OBS Studio 33 or newer**, 64-bit.
- **License:** GPL-3.0-or-later. No telemetry, no ads, no bundled third-party
  code with an incompatible license.

## Features

- Automatic now-playing detection: title, artist, album, track number, artwork,
  playback state, position and duration.
- Selector that prefers the source that is actually producing audio, with
  hysteresis so the overlay does not flicker between players.
- Multiple players at once: a short sound (notification, browser video) does not
  steal the overlay from music that keeps playing.
- Overlay is an OBS browser source driven by private `browser_source` events, so
  any HTML/CSS theme works. Several themes ship in `data/themes/`.
- Configurable in source properties: theme, size, centering, source filter,
  poll interval, and which fields to show (artwork, album, source app, state,
  progress).
- UI and themes localized: English and Russian.
- Display only: the plugin never controls playback and never sends data anywhere.
- Optional HTTP adapters for players without a system media session (VLC,
  MPC-HC/MPC-BE, foobar2000/DeaDBeeF via Beefweb). They are probed on localhost
  only.
- Optional browser extension (Chrome, Edge, Firefox) for media sessions that do
  not reach the OS (see `extension/`).

## Requirements

| Platform | Status | Backend |
| --- | --- | --- |
| Windows 10 1809+ / 11 | **Stable** | Windows SMTC (`Windows.Media.Control`) + Core Audio |
| Linux (Ubuntu 22.04+, Arch) | **Beta** | MPRIS over D-Bus |
| macOS 13+ | **Preview** | MediaRemoteAdapter + AppleScript fallback |

OBS 33.0.0 or newer is required on every platform. macOS is marked preview
because it depends on the system MediaRemote framework through a helper
process; the AppleScript fallback is limited to Spotify and Music.

## Install

The shortest path on Windows is the setup executable from the release page
(`playing-right-now-<version>-windows-x64-setup.exe`):

1. Close OBS.
2. Run the setup and follow the wizard. It installs the plugin into
   `C:\ProgramData\obs-studio\plugins\playing-right-now\` and registers an
   uninstaller in **Apps & features**.
3. Start OBS, add a source of type **Playing Right Now**.
4. Choose a theme in the source properties if you do not want the default.

Manual install from the archive:

1. Close OBS.
2. Unpack the release archive into the OBS plugin directory:
   - Windows: `C:\ProgramData\obs-studio\plugins\playing-right-now\`
     (`playing-right-now.dll` and the `data` folder next to it).
   - Linux: `~/.config/obs-studio/plugins/playing-right-now/` with
     `bin/64bit/playing-right-now.so` and `data/`.
   - macOS: `~/Library/Application Support/obs-studio/plugins/playing-right-now.plugin/`.
3. Start OBS, add a source of type **Playing Right Now**.
4. Choose a theme in the source properties if you do not want the default.

Building from source: see [docs/BUILD.md](docs/BUILD.md).

## Usage

Start playback in any application. The source updates itself; nothing else is
required. If the source shows nothing:

- Check that the player publishes a system media session (Windows: volume
  flyout "now playing" card; Linux: MPRIS player visible in a playerctl list).
- Some players need to be restarted after enabling their media session.
- On Windows, DRM-protected content (Netflix, some streaming services) may
  publish no metadata — that is a system restriction, not a plugin bug.
- For players without OS integration, configure an adapter (see
  [docs/ADAPTERS.md](docs/ADAPTERS.md)).

## Themes

A theme is a folder with an `index.html` file. It receives a DOM `CustomEvent`
named `obsNowPlayingUpdate` with the track as `event.detail`, and
`obsNowPlayingClear` when playback stops. See [docs/THEMES.md](docs/THEMES.md)
and [docs/STATE.md](docs/STATE.md) for the full contract.

Bundled themes:

| Theme | Look |
| --- | --- |
| `default` | Artwork card with title, artist, album, progress |
| `minimal` | Single transparent line: "Artist — Title", scrolls when long |
| `ticker` | Full-width scrolling marquee for narrow overlays |
| `square` | Square album-art tile with a caption that scrolls long lines |

## Privacy

The plugin reads local platform APIs and localhost player web interfaces. It
does not collect analytics and does not download anything automatically.
When a browser session carries no page URL or category (the usual
Firefox/LibreWolf case) and the overlay is set to music only, the plugin asks
YouTube whether the playing video is music: it sends the track title (and
artist or channel, when present) to `youtube.com/youtubei`, and no cookies,
account data or browsing history are involved. The optional browser extension
talks to a local native host over stdin/stdout only; when it reports the page
category no network request is made.

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — components, threads, backends.
- [docs/STATE.md](docs/STATE.md) — event and JSON contract for themes.
- [docs/THEMES.md](docs/THEMES.md) — writing a theme.
- [docs/ADAPTERS.md](docs/ADAPTERS.md) — HTTP adapters and their settings.
- [docs/BUILD.md](docs/BUILD.md) — build, test, package, install.
- [docs/UPDATES.md](docs/UPDATES.md) — update manifest and release flow.
- [docs/LIMITATIONS.md](docs/LIMITATIONS.md) — known platform limits.
- [extension/README.md](extension/README.md) — optional browser extension.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
