# Writing a theme

A theme is a folder containing `index.html` plus any assets. It is loaded in an
OBS browser source, so it is ordinary HTML/CSS/JS with no build step. The state
contract is in [STATE.md](STATE.md).

## Where themes live

```
<plugin root>/data/themes/<name>/index.html
```

The `theme` property accepts:

- a theme name (`default`, `minimal`, …) — resolved under `data/themes/`;
- a path to a folder or an `.html` file, absolute or relative to the plugin;
- a full `http://`, `https://` or `file://` URL.

A missing theme falls back to `default` and logs a warning. When editing a theme
on disk, use the source properties "Refresh" workflow: changing the theme value
and applying reloads the browser source. There is no live CSS reload.

## Canvas

The browser source is created at 1920×1080 with 30 fps, transparent background,
`shutdown=false`. The theme should fill the canvas and position its content
itself. OBS scales the source, so use `clamp()`/`vmin` rather than fixed pixels
if the overlay must look right at any size.

## Minimal theme

```html
<!doctype html>
<html lang="en">
<head><meta charset="utf-8">
<style>
  html, body { margin: 0; height: 100%; background: transparent;
    font: 600 clamp(18px, 1.6vw, 34px)/1.25 system-ui, sans-serif; color: #fff; }
  #line { position: fixed; left: 40px; bottom: 40px; opacity: 0;
    transition: opacity .35s ease; text-shadow: 0 2px 12px #000; }
  #line.on { opacity: 1; }
</style></head>
<body><div id="line"></div>
<script>
  const line = document.getElementById("line");
  window.addEventListener("obsNowPlayingUpdate", (event) => {
    const d = event.detail;
    line.textContent = d.artist ? d.artist + " — " + d.title : d.title;
    line.classList.add("on");
  });
  window.addEventListener("obsNowPlayingClear", () => line.classList.remove("on"));
</script></body>
</html>
```

## Rules that keep themes robust

1. Never call `JSON.parse(event.detail)`; it is already an object.
2. Never assume `album`, `artwork`, `artist` or `durationMs` exist.
3. Start with the overlay hidden and reveal it on the first update.
4. Escape text with `textContent`, not `innerHTML`, to avoid breaking on quotes.
5. Do not fetch remote resources; themes must work offline.
6. Do not use `visibilitychange` or timers to detect playback; clear is an event.
7. Place the card with `options.anchor` - one of `top-left`, `top`, `top-right`,
   `left`, `center`, `right`, `bottom-left`, `bottom`, `bottom-right`. Treat an
   unknown value as `center`; the plugin already validates it, but a page can
   receive the event from anywhere.
8. Rewrite the text only when it changes. Updates repeat every two seconds while
   media plays, so rebuilding the DOM on every event restarts any running
   marquee; the bundled themes compare a content key and skip unchanged text.
   Scroll content that does not fit instead of silently cutting it off.
9. Drive the progress bar from a local anchor, not from the raw sample. Players
   report a coarse `positionMs` (Spotify about once a second, browsers only on
   play/pause/seek) and may drop `durationMs` for a poll or two. Re-anchoring on
   every event makes the bar trail, stutter and vanish: keep `positionMs` +
   `performance.now()`, advance it while `playing`, re-anchor only when the
   sample moved by more than three seconds or the track changed, and keep the
   last duration for a few seconds before hiding the bar.

## Localization

The plugin UI is translated (`data/locale/en-US.ini`, `ru-RU.ini`). Values that
contain spaces must be double-quoted: OBS's locale parser stops at the first
unquoted whitespace, so `ShowArtwork="Show artwork"` is required. The
`prn-locale` CTest check enforces this. Theme text is the theme author's
responsibility; `default` is language-neutral.

## Bundled themes

| Name | Description |
| --- | --- |
| `default` | Artwork card, animated equalizer, progress bar. |
| `minimal` | One centered line; long text scrolls. |
| `ticker` | Full-width scrolling marquee for narrow overlays. |
| `square` | Album-art square with a caption that scrolls long lines. |

Copy a bundled theme as the starting point: it already handles paused artwork,
progress interpolation and clear.
