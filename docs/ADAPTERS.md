# HTTP adapters

Some players have no system media session but expose a local web interface.
The plugin probes the common endpoints automatically; nothing needs to be
enabled in the plugin for the default ports.

All requests go to `127.0.0.1` over plain HTTP, with a 250 ms timeout, on a
dedicated thread. A closed port is a failed connect, so an unused adapter costs
almost nothing.

| Adapter | Default endpoint | What it reads |
| --- | --- | --- |
| VLC | `http://127.0.0.1:8080/requests/status.json` | title, artist, album, time, length, state |
| MPC-HC / MPC-BE | `http://127.0.0.1:13579/status.json` | file name, state, position, duration, rate |
| Beefweb (foobar2000, DeaDBeeF) | `http://127.0.0.1:8880/api/player?columns=%artist%,%title%,%album%` | `columns`, `playbackState`, `position`, `duration` |

## Enabling the player side

**VLC** — Tools → Preferences → All → Interface → Main interfaces → check
*Web interface*, then Lua → Lua HTTP → set a password. The password is required
by VLC and must be given to the plugin (see below). VLC does not expose the
artist/album for all formats; when its metadata is empty, the file name is used.

**MPC-HC / MPC-BE** — Options → Web Interface → check *Listen on port* (13579
by default). No authentication by default.

**foobar2000 / DeaDBeeF** — install the [Beefweb](https://github.com/hyperblast/beefweb)
component and leave the default `http://localhost:8880`.

## Configuration

Adapters are configured with environment variables read when the source starts
(restart OBS after changing them):

| Variable | Meaning |
| --- | --- |
| `PRN_VLC_URL` | Full status URL, overrides the default and the password. |
| `PRN_VLC_PASSWORD` | Password for the default VLC endpoint. |
| `PRN_MPC_URL` | Full MPC status URL (custom host/port). |
| `PRN_BEEFWEB_URL` | Full Beefweb player URL. |
| `PRN_ADAPTERS=none` | Disable all HTTP adapters. |

Example (PowerShell, current user):

```powershell
[Environment]::SetEnvironmentVariable("PRN_VLC_PASSWORD", "secret", "User")
```

Then restart OBS. The UI for per-source adapter settings is planned; environment
variables keep v1 simple and avoid storing secrets in scene collections.

## Behaviour

- Adapter candidates are marked `kind: "adapter"` and scored slightly below a
  system session (`confidence` 0.7). The selector still prefers a playing source.
- If a system session and an adapter report the same title+artist, the adapter
  candidate is dropped.
- Position is interpolated between probes from the last sample time.
- Adapter failures are silent; they never log per poll and never block the
  overlay.

## Why not use each player's plugin API directly?

Spotify's Web API and similar services require OAuth, user consent and send data
to third parties; the plugin deliberately stays OS-local. HTTP adapters are only
used for players that already expose a documented local interface.
