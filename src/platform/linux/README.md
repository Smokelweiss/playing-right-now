# Linux backend (MPRIS)

Implementation: `src/platform/linux/mpris_source.cpp`.

- Opens a private GDBus connection on a dedicated thread.
- Enumerates `org.mpris.MediaPlayer2.*` bus names via `ListNames` and creates a
  proxy for each player.
- Reads `PlaybackStatus`, `Metadata` (`xesam:title`, `xesam:artist`,
  `xesam:album`, `xesam:albumArtist`, `xesam:genre`, `xesam:trackNumber`,
  `mpris:artUrl`, `mpris:length`), `Position` and `Rate`.
- `xml_escape`/D-Bus variants are handled manually; no extra dependency beyond
  GIO.
- A player whose proxy errors three times in a row is blacklisted until it
  reappears on the bus, so a broken player cannot spam the log or slow polling.
- Audio level is not available through MPRIS; the selector scores on playback
  state and metadata freshness alone.

Status: **beta**. The code is compile-checked in CI on Ubuntu, but runtime
behaviour has not been verified on real hardware in this repository yet. Use the
CLI (`playing-right-now-cli --watch`) to check it in a VM; `playerctl` is a good
reference implementation to compare against.

Known gaps:

- Some players report a zero position until playback actually starts.
- Artwork URLs may be `file://` or remote `http(s)` URLs; the overlay loads them
  directly.
- Browsers publish MPRIS only when a tab is actively playing media.
