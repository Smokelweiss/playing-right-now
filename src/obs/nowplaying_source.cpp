/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * OBS source "playing_right_now":
 *   Detection runs on a background thread (never on the OBS render thread);
 *   the overlay is an OBS browser source fed through the obs-browser
 *   `javascript_event` proc handler, which dispatches a DOM CustomEvent
 *   ("obsNowPlayingUpdate") inside the theme page.
 */
#include "obs/nowplaying_source.hpp"

#include "core/adapters.hpp"
#include "core/browser_title.hpp"
#include "core/extension_state.hpp"
#include "core/filter.hpp"
#include "core/music_filter.hpp"
#include "core/overlay_hold.hpp"
#include "core/selector.hpp"
#include "core/track_text.hpp"
#include "core/youtube_music.hpp"
#include "platform_interface.hpp"

#include <obs-module.h>
#include <util/bmem.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define SETTING_THEME "theme"
#define SETTING_SIZE "size"
#define SETTING_ANCHOR "anchor"
#define SETTING_CONTENT "content"
#define SETTING_FADE "fade_ms"
#define SETTING_SOURCE_FILTER "source_filter"
#define SETTING_POLL_INTERVAL "poll_interval"
#define SETTING_SHOW_ARTWORK "show_artwork"
#define SETTING_SHOW_ALBUM "show_album"
#define SETTING_SHOW_SOURCE "show_source"
#define SETTING_SHOW_STATUS "show_status"
#define SETTING_SHOW_PROGRESS "show_progress"

namespace prn {

namespace {

constexpr int32_t kDefaultPollMs = 200;
constexpr int32_t kDefaultFadeMs = 400;
constexpr const char *kDefaultTheme = "default";
constexpr const char *kDefaultSize = "medium";
constexpr const char *kDefaultAnchor = "center";
constexpr const char *kDefaultContent = "music";
// Re-send the current state even when it did not change. The overlay page can
// finish loading (or be reloaded by OBS) after the first publish, and a paused
// track keeps the same JSON, so a change-only publisher would leave the
// overlay permanently empty.
constexpr int64_t kRepublishMs = 2000;

int64_t steady_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string lower_ascii(std::string value)
{
  for (char &c : value)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}

struct Dimensions {
  int32_t width;
  int32_t height;
};

// The browser page is exactly as large as the widget, so a scene item's
// selection box matches what the viewer sees and the source can be dragged
// anywhere on the canvas instead of being a full-screen transparent layer.
Dimensions dimensions_for(const std::string &size)
{
  if (size == "small")
    return {480, 120};
  if (size == "large")
    return {960, 270};
  return {640, 180};
}

// 0 is a valid choice ("instant"), so a missing key must be distinguished from
// a saved zero: only a user-chosen value counts.
int32_t read_fade(obs_data_t *settings)
{
  const int32_t fade = static_cast<int32_t>(obs_data_get_int(settings, SETTING_FADE));
  if (!obs_data_has_user_value(settings, SETTING_FADE))
    return kDefaultFadeMs;
  return std::clamp(fade, 0, 5000);
}

// Anchors understood by every theme: four corners, four sides and the centre.
// An unknown value (a hand-edited config) falls back to centre so the card can
// never be pinned outside the box.
const char *const kAnchors[] = {
    "top-left",    "top",    "top-right",
    "left",        "center", "right",
    "bottom-left", "bottom", "bottom-right",
};

std::string read_anchor(obs_data_t *settings)
{
  const char *raw = obs_data_get_string(settings, SETTING_ANCHOR);
  const std::string value = raw ? raw : "";
  for (const char *anchor : kAnchors)
    if (value == anchor)
      return value;
  return kDefaultAnchor;
}

struct OverlayOptions {
  bool artwork{true};
  bool album{true};
  bool source{true};
  bool status{true};
  bool progress{true};
  int32_t fade_ms{kDefaultFadeMs};
  // Where the card sits inside the source box. Themes know the same nine names.
  std::string anchor{kDefaultAnchor};
};

struct SourceData {
  obs_source_t *context{nullptr};
  obs_source_t *browser{nullptr};
  std::unique_ptr<DetectionService> service;
  std::thread worker;
  std::atomic<bool> stop{false};
  std::atomic<bool> republish{false};
  std::mutex mutex; // guards browser, last_json and the resolved theme
  std::string last_json;
  std::string theme;
  std::string size{kDefaultSize};
  std::string content{kDefaultContent};
  std::string source_filter;
  std::string theme_url;
  OverlayOptions options;
  int32_t poll_interval{kDefaultPollMs};
  int32_t width{640};
  int32_t height{180};
  bool browser_showing{false};
  // Only the worker thread touches this; it caches the YouTube verdict per
  // track so a playing song is not looked up again on every poll.
  YoutubeMusicLookup youtube_lookup;
};

const char *source_name(void *) { return obs_module_text("PlayingRightNow"); }

// ---------------------------------------------------------------------------
// JSON contract (see docs/STATE.md). Every string must be escaped: media
// titles routinely contain quotes, backslashes and control characters.
// ---------------------------------------------------------------------------
std::string json_escape(const std::string &value)
{
  std::string out;
  out.reserve(value.size() + 8);
  for (const char c : value) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (static_cast<unsigned char>(c) < 0x20) {
        // Control characters are not valid in JSON strings.
        char buf[7];
        snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
        out += buf;
      } else {
        out += c;
      }
      break;
    }
  }
  return out;
}

std::string build_state_json(const NowPlayingState &st, const OverlayOptions &opt,
                             const std::string &escaped_artwork,
                             bool include_volatile = true)
{
  std::string j = "{\"v\":1";
  j += ",\"sourceId\":\"" + json_escape(st.source_id) + "\"";
  j += ",\"appId\":\"" + json_escape(st.app_id) + "\"";
  j += ",\"appName\":\"" + json_escape(st.app_name) + "\"";
  j += ",\"kind\":\"" + json_escape(kind_to_string(st.kind)) + "\"";
  j += ",\"status\":\"" + json_escape(status_to_string(st.status)) + "\"";
  j += std::string(",\"playing\":") + (st.status == PlaybackStatus::Playing ? "true" : "false");
  j += ",\"title\":\"" + json_escape(st.title) + "\"";
  j += ",\"artist\":\"" + json_escape(st.artist) + "\"";

  if (opt.album && !st.album.empty())
    j += ",\"album\":\"" + json_escape(st.album) + "\"";
  if (opt.artwork && !escaped_artwork.empty())
    j += ",\"artwork\":\"" + escaped_artwork + "\"";

  if (include_volatile) {
    j += ",\"positionMs\":" + std::to_string(st.position_ms > 0 ? st.position_ms : 0);
    j += ",\"updatedAtMs\":" + std::to_string(st.updated_at_ms);
  }
  j += ",\"durationMs\":" + std::to_string(st.duration_ms > 0 ? st.duration_ms : 0);
  j += std::string(",\"options\":{\"artwork\":") + (opt.artwork ? "true" : "false");
  j += std::string(",\"album\":") + (opt.album ? "true" : "false");
  j += std::string(",\"source\":") + (opt.source ? "true" : "false");
  j += std::string(",\"status\":") + (opt.status ? "true" : "false");
  j += std::string(",\"progress\":") + (opt.progress ? "true" : "false");
  j += ",\"fadeMs\":" + std::to_string(opt.fade_ms > 0 ? opt.fade_ms : 0);
  j += ",\"anchor\":\"" + json_escape(opt.anchor) + "\"}";
  j += "}";
  return j;
}

// ---------------------------------------------------------------------------
// Themes live in <plugin data>/themes/<name>/index.html. A property value may
// also be a http(s)/file URL or an absolute path, which is passed through.
// ---------------------------------------------------------------------------
std::string to_file_url(const std::filesystem::path &path)
{
  std::string out = "file:///";
  const std::string generic = path.generic_string();
  if (!generic.empty() && generic.front() == '/') {
    out.pop_back(); // file:// + /absolute/path
  }
  for (const char c : generic) {
    switch (c) {
    case ' ':
      out += "%20";
      break;
    case '%':
      out += "%25";
      break;
    case '#':
      out += "%23";
      break;
    case '?':
      out += "%3F";
      break;
    default:
      out += c;
      break;
    }
  }
  return out;
}

std::string resolve_theme_url(const std::string &theme)
{
  try {
    if (theme.find("://") != std::string::npos)
      return theme;

    std::filesystem::path requested = theme.empty() ? kDefaultTheme : theme;
    if (requested.is_absolute()) {
      if (!std::filesystem::exists(requested))
        return {};
      if (std::filesystem::is_directory(requested))
        requested /= "index.html";
      return std::filesystem::exists(requested) ? to_file_url(requested) : std::string{};
    }

    std::string relative = "themes/" + requested.generic_string();
    if (requested.extension().empty())
      relative += "/index.html";

    char *module_file = obs_module_file(relative.c_str());
    if (module_file) {
      std::filesystem::path resolved{module_file};
      bfree(module_file);
      if (std::filesystem::exists(resolved))
        return to_file_url(resolved);
    }
  } catch (...) {
    // Fall through to "no theme" below.
  }
  return {};
}

std::string resolve_theme_with_fallback(const std::string &theme)
{
  std::string url = resolve_theme_url(theme);
  if (!url.empty() || theme.empty() || theme == kDefaultTheme)
    return url;

  blog(LOG_WARNING, "[playing-right-now] theme '%s' not found, using the default theme",
       theme.c_str());
  return resolve_theme_url(kDefaultTheme);
}

// Themes ship in <plugin data>/themes. The property dialog lists whatever is
// installed there, so a user can drop a custom theme folder next to the bundled
// ones and pick it from the dropdown without typing a path.
std::filesystem::path themes_root()
{
  char *module_file = obs_module_file("themes/default/index.html");
  if (!module_file)
    return {};
  std::filesystem::path page{module_file};
  bfree(module_file);
  return page.parent_path().parent_path();
}

std::vector<std::string> available_themes()
{
  std::vector<std::string> names;
  try {
    const std::filesystem::path root = themes_root();
    if (!root.empty()) {
      for (const auto &entry : std::filesystem::directory_iterator(root)) {
        std::error_code ec;
        if (!entry.is_directory(ec))
          continue;
        if (!std::filesystem::exists(entry.path() / "index.html"))
          continue;
        names.push_back(entry.path().filename().string());
      }
    }
  } catch (...) {
    // Fall through to the bundled names below.
  }

  if (names.empty())
    names = {"default", "minimal", "square", "ticker"};

  std::sort(names.begin(), names.end());
  const auto it = std::find(names.begin(), names.end(), kDefaultTheme);
  if (it != names.end() && it != names.begin())
    std::iter_swap(names.begin(), it);
  return names;
}

std::string theme_label(const std::string &name)
{
  if (name.empty())
    return name;
  std::string label = name;
  label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
  return label;
}

// ---------------------------------------------------------------------------
// Overlay plumbing
// ---------------------------------------------------------------------------
const char *lookup_outcome_name(LookupOutcome outcome)
{
  switch (outcome) {
  case LookupOutcome::Music:
    return "music";
  case LookupOutcome::NotMusic:
    return "not-music";
  default:
    return "unknown";
  }
}

void publish(SourceData *sd, const std::string &json, bool clear)
{
  proc_handler_t *ph = obs_source_get_proc_handler(sd->browser);
  if (!ph) {
    blog(LOG_WARNING, "[playing-right-now] browser source has no proc handler");
    return;
  }
  calldata_t cd = {};
  calldata_init(&cd);
  calldata_set_string(&cd, "eventName", clear ? "obsNowPlayingClear" : "obsNowPlayingUpdate");
  calldata_set_string(&cd, "jsonString", json.c_str());
  proc_handler_call(ph, "javascript_event", &cd);
  calldata_free(&cd);
}

void worker_loop(SourceData *sd)
{
  Selector selector;
  bool published = false;
  // What is actually on screen. An app can hand its media session to another
  // paused tab (same AUMID); that tab must not replace the track the viewer is
  // still watching until the overlay really hides.
  std::string published_title;
  std::string published_artist;
  std::string published_source_id;
  // Whether the frame on screen came from a browser tab. Only a browser drops
  // and re-installs its media session between two tracks; a desktop player that
  // removes its session has really stopped and must hide at the stop grace.
  bool published_web = false;
  // The last state sent to the browser including progress. A browser-source
  // reload republishes it, so the theme keeps its progress bar instead of
  // snapping back to 0 %.
  std::string last_full_json;
  bool logged_first = false;
  bool logged_empty = false;
  bool logged_hold = false;
  int64_t last_publish_ms = 0;
  int64_t empty_since_ms = 0;
  std::string artwork_raw;
  std::string artwork_escaped;
  // A failed lookup is retried by the lookup cache every 30 s; the log line is
  // throttled per title for five minutes. Without that, two nearby sessions
  // (a stream tab and an ad) rewrote a single "last title" flag on every poll
  // and printed the same warning ten times a second.
  std::map<std::string, int64_t> lookup_failure_logged_ms;
  std::string selected_label;
  std::string logged_content;
  std::string last_filter;
  std::string last_content;

  // Transition-only diagnostics: the overlay behaviour is a chain of
  // timestamps (what the platform reports -> what the filter accepts -> what
  // the selector picks -> what the browser is told), so every line carries the
  // worker clock and only a change is logged. This is what makes a delayed or
  // unexpected show/hide visible after the fact.
  const int64_t trace_start = steady_ms();
  const auto trace = [&](const std::string &line) {
    blog(LOG_INFO, "[prn-trace] +%lldms %s", static_cast<long long>(steady_ms() - trace_start),
         line.c_str());
  };

  struct ProbeState {
    std::string source_id;
    std::string label;
    std::string status;
    std::string music;
    bool allowed{true};
    bool audible{false};
    bool audio_pending{false};
    int64_t audio_pending_since{0};
    int64_t playing_since_ms{0};
  };
  std::map<std::string, ProbeState> probes;
  // Per app: the title and artist that were on screen last, see the
  // canonicalisation in the poll loop.
  std::map<std::string, std::pair<std::string, std::string>> canonical_titles;
  // Last window-title decision reported per source, so a video keeps its
  // correction without a trace line on every poll.
  std::map<std::string, std::string> logged_window_titles;
  // The raw spelling that was reported for a source when the canonicalisation
  // last logged it. A paused web player repeats its last title on every poll,
  // so without this the trace would repeat one line forever.
  std::map<std::string, std::string> logged_variants;
  // Per app: the probe key that won the duplicate-session tie-break last time,
  // so an unstable enumeration order cannot flip the overlay between two
  // equally plausible browser windows.
  std::map<std::string, std::string> dedupe_winner;
  // When the frame on screen last belonged to a playing track, and the
  // filter/content that was in force then. A browser that drops its session
  // between two tracks returns only after ~2.7 s; holding the frame through
  // the pause grace avoids a hide/show blink. A filter or content change must
  // hide immediately, so those are compared too.
  int64_t last_playing_ms = 0;
  std::string visible_filter;
  std::string visible_content;
  bool logged_handoff = false;

  const auto probe_key = [](const NowPlayingState &st) {
    return st.source_id + "\x1f" + st.title + "\x1f" + st.artist;
  };
  const auto probe_label = [](const NowPlayingState &st) {
    std::string app = st.app_name.empty() ? st.app_id : st.app_name;
    if (app.empty())
      app = st.source_id;
    std::string label = app + " '" + st.title + "'";
    if (!st.artist.empty())
      label += " — '" + st.artist + "'";
    return label;
  };
  const auto describe = [&](const NowPlayingState &st) {
    std::string text = probe_label(st) + " src=" + st.source_id;
    text += " status=" + std::string(status_to_string(st.status));
    text += " audio=" + std::to_string(st.audio_level);
    if (st.pid > 0)
      text += " pid=" + std::to_string(st.pid);
    if (!st.media_type.empty())
      text += " media=" + st.media_type;
    if (!st.album.empty())
      text += " album='" + st.album + "'";
    if (!st.web_host.empty())
      text += " host=" + st.web_host;
    if (st.duration_ms > 0) {
      text += " pos=" + std::to_string(st.position_ms / 1000) + "s/" +
              std::to_string(st.duration_ms / 1000) + "s";
    }
    return text;
  };

  {
    std::lock_guard<std::mutex> lock(sd->mutex);
    logged_content = sd->content;
    last_filter = sd->source_filter;
    last_content = sd->content;
    trace("worker: start content=" + sd->content + " filter='" + sd->source_filter + "' poll=" +
          std::to_string(sd->poll_interval) + "ms fade=" + std::to_string(sd->options.fade_ms) + "ms");
  }

  while (!sd->stop.load()) {
    const bool force_publish = sd->republish.exchange(false);
    OverlayOptions options;
    std::string filter;
    std::string content;
    int32_t interval;
    {
      std::lock_guard<std::mutex> lock(sd->mutex);
      options = sd->options;
      filter = sd->source_filter;
      content = sd->content;
      interval = sd->poll_interval;
    }

    if (content != logged_content) {
      trace("worker: content -> " + content);
      logged_content = content;
    }
    // A filter or content change may or may not reject the frame on screen.
    // The decision waits until the new poll has classified the candidates:
    // only a source the new settings actually exclude disappears at once, a
    // source they still allow keeps its pause grace and switch hysteresis.
    const bool settings_changed = filter != last_filter || content != last_content;
    last_filter = filter;
    last_content = content;

    const int64_t poll_started = steady_ms();
    auto candidates = sd->service->poll(steady_ms());
    const int64_t poll_cost = steady_ms() - poll_started;
    if (poll_cost >= 500)
      trace("poll: took " + std::to_string(poll_cost) + " ms");

    // Firefox and LibreWolf keep the media-session title of the first video of
    // a session while the tab moves on to another one (verified live: the
    // artist, the length and the position change, the title stays). The
    // window caption names the active tab, and a caption is plain visible
    // text, not page content. A caption that disagrees with the session is
    // checked against YouTube: a video with the same title and length replaces
    // the stale one, a contradicting length proves the caption belongs to
    // another tab, and an inconclusive answer still beats a title known to
    // name something else.
    for (auto &c : candidates) {
      if (!c.valid || c.pid <= 0 || c.title.empty() || c.duration_ms <= 0)
        continue;

      std::vector<std::string> pages;
      if (!browser_page_titles(c.pid, pages))
        continue;

      for (const auto &page : pages) {
        if (normalize_title(page) == normalize_title(c.title)) {
          // Nothing to correct: the caption still proves that this browser's
          // window was found, which is what a later correction relies on.
          if (logged_window_titles[c.source_id] != std::string("confirmed\x1f") + page) {
            logged_window_titles[c.source_id] = std::string("confirmed\x1f") + page;
            trace("candidate title confirmed by the window " + probe_label(c));
          }
          break;
        }

        std::string resolved;
        const IdentifyVerdict verdict = sd->youtube_lookup.identify_video(
            page, c.artist, c.duration_ms, resolved, &sd->stop);

        const char *verdict_name = verdict == IdentifyVerdict::Matched
                                       ? "matched"
                                       : (verdict == IdentifyVerdict::Mismatched
                                              ? "mismatched"
                                              : "unidentified");
        const std::string stamp = std::string(verdict_name) + '\x1f' + page + '\x1f' + c.title;
        const bool report = logged_window_titles[c.source_id] != stamp;

        if (verdict == IdentifyVerdict::Matched && !resolved.empty()) {
          const std::string previous = c.title;
          c.title = resolved;
          if (report) {
            logged_window_titles[c.source_id] = stamp;
            trace("candidate title from the window " + probe_label(c) + ": '" + previous +
                  "' -> '" + resolved + "'");
          }
          break;
        }
        if (verdict == IdentifyVerdict::Mismatched) {
          if (report) {
            logged_window_titles[c.source_id] = stamp;
            trace("candidate title from the window '" + page + "': length does not match " +
                  describe(c) + ", keeping '" + c.title + "'");
          }
          break;
        }
        // Unknown: no answer, so the caption is used as it is. It names a
        // video the browser is showing, while the session title is known to
        // lag behind.
        if (report) {
          logged_window_titles[c.source_id] = stamp;
          trace("candidate title from the window " + probe_label(c) + ": caption '" + page + "'");
        }
        c.title = page;
        break;
      }
    }

    // Web players rewrite their media title while a page loads: the first
    // report says "Never Gonna Give You Up (Official Video) (4K Remaster)"
    // and a moment later "Never Gonna Give You Up (Official Music Video)".
    // Without this canonicalisation the rewrite looks like a new track: the
    // lookup runs again and the overlay restarts its entry animation. The last
    // title that actually played per app is kept and reused while the new one
    // is only another spelling of the same song.
    for (auto &c : candidates) {
      if (!c.valid || c.title.empty())
        continue;
      const auto known = canonical_titles.find(c.source_id);
      const bool same_artist =
          known != canonical_titles.end() &&
          normalize_title(c.artist) == normalize_title(known->second.second);
      if (known != canonical_titles.end() && same_artist &&
          same_track_variant(c.title, known->second.first)) {
        if (c.title != known->second.first && logged_variants[c.source_id] != c.title) {
          trace("candidate title variant " + probe_label(c) + ": keeping '" +
                known->second.first + "'");
          logged_variants[c.source_id] = c.title;
        }
        c.title = known->second.first;
        c.artist = known->second.second;
      } else if (c.status == PlaybackStatus::Playing) {
        canonical_titles[c.source_id] = {c.title, c.artist};
        logged_variants.erase(c.source_id);
      }
    }

    const bool content_music = content == "music";
    std::map<std::string, bool> seen;
    std::vector<NowPlayingState> accepted;
    accepted.reserve(candidates.size());

    for (const auto &c : candidates) {
      if (!c.valid)
        continue;

      const int64_t now = steady_ms();
      const std::string key = probe_key(c);
      const bool allowed = source_matches(c, filter);
      const bool audible = c.audio_level > 8;
      const auto inserted = probes.emplace(key, ProbeState{});
      ProbeState &probe = inserted.first->second;
      const std::string label = probe_label(c);
      seen[key] = true;

      if (inserted.second) {
        probe.source_id = c.source_id;
        probe.label = label;
        probe.status = status_to_string(c.status);
        probe.allowed = allowed;
        probe.audible = audible;
        if (c.status == PlaybackStatus::Playing)
          probe.playing_since_ms = now;
        trace("candidate + " + describe(c));
      } else {
        const std::string status = status_to_string(c.status);
        if (status != probe.status) {
          std::string extra;
          if (c.duration_ms > 0)
            extra = " pos=" + std::to_string(c.position_ms / 1000) + "s/" +
                    std::to_string(c.duration_ms / 1000) + "s";
          trace("candidate status " + label + ": " + probe.status + " -> " + status + " (audio=" +
                std::to_string(c.audio_level) + ")" + extra);
          probe.status = status;
          // The session that just (re)started playing is the one Windows treats
          // as current when two windows of the same app are active.
          if (c.status == PlaybackStatus::Playing)
            probe.playing_since_ms = now;
        }
        if (audible != probe.audible) {
          // Core Audio peaks flicker between tracks and during quiet passages;
          // only a stable crossing counts as "sound started/stopped".
          if (probe.audio_pending != audible) {
            probe.audio_pending = audible;
            probe.audio_pending_since = now;
          } else if (now - probe.audio_pending_since >= 600) {
            trace(std::string("candidate audio ") + label + ": " +
                  (audible ? "audible" : "silent") + " (level=" + std::to_string(c.audio_level) +
                  ")");
            probe.audible = audible;
            probe.audio_pending = audible;
            probe.audio_pending_since = 0;
          }
        } else {
          probe.audio_pending = audible;
          probe.audio_pending_since = 0;
        }
        if (allowed != probe.allowed) {
          trace("candidate filter " + label + ": " +
                (allowed ? "accepted" : "hidden by source filter"));
          probe.allowed = allowed;
        }
        probe.label = label;
      }

      const auto set_music = [&](const std::string &value) {
        if (probe.music == value)
          return;
        probe.music = value;
        trace("candidate music " + label + " (status=" + probe.status + "): " + value);
      };

      if (!allowed) {
        set_music("filtered by source filter");
        continue;
      }

      if (content_music) {
        const MusicVerdict verdict = classify_music(c);
        if (verdict == MusicVerdict::Music) {
          set_music("music");
        } else if (verdict == MusicVerdict::NotMusic) {
          set_music("not-music (known from the session)");
          continue;
        } else {
          const int64_t lookup_started = steady_ms();
          const LookupOutcome outcome =
              sd->youtube_lookup.lookup_music(c.title, c.artist, &sd->stop);
          const int64_t lookup_ms = steady_ms() - lookup_started;
          set_music(std::string("lookup:") + lookup_outcome_name(outcome));
          if (lookup_ms >= 50) {
            trace("candidate lookup " + label + ": " + lookup_outcome_name(outcome) + " in " +
                  std::to_string(lookup_ms) + " ms");
          }
          if (outcome != LookupOutcome::Music) {
            if (outcome == LookupOutcome::Unknown) {
              const std::string key = normalize_title(c.title);
              const int64_t now = steady_ms();
              const auto logged = lookup_failure_logged_ms.find(key);
              if (logged == lookup_failure_logged_ms.end() ||
                  now - logged->second >= 5 * 60 * 1000) {
                lookup_failure_logged_ms[key] = now;
                blog(LOG_WARNING,
                     "[playing-right-now] YouTube music lookup failed for '%s' "
                     "(artist '%s'): %s; the track stays hidden until the lookup "
                     "succeeds",
                     c.title.c_str(), c.artist.c_str(),
                     sd->youtube_lookup.last_error().c_str());
              }
            }
            continue;
          }
        }
      } else {
        set_music("all content, no music filter");
      }

      accepted.push_back(c);
    }

    // The dedupe map is the only unbounded part of the loop above; titles
    // repeat, so this is a safety valve rather than a normal path.
    if (lookup_failure_logged_ms.size() > 64)
      lookup_failure_logged_ms.clear();

    // One app can expose several SMTC sessions at once (two browser windows or
    // two profiles) and Windows only tells us their shared AUMID. Keep the
    // session that is actually playing; otherwise the selector, the trace and
    // the overlay would each pick a different one of them.
    if (accepted.size() > 1) {
      const auto rank = [](const NowPlayingState &st) {
        int r = 0;
        if (st.status == PlaybackStatus::Playing)
          r += 4;
        else if (st.status == PlaybackStatus::Paused)
          r += 1;
        // A session that publishes a real timeline is the one the progress bar
        // and the identity checks can work with: a 0/0 session is a live
        // stream, an ad, or a player that never published seek data, and it
        // must not win over a real track that is playing at the same time.
        if (st.duration_ms > 0)
          r += 2;
        return r;
      };
      const auto started_at = [&](const NowPlayingState &st) {
        const auto it = probes.find(probe_key(st));
        return it == probes.end() ? 0 : it->second.playing_since_ms;
      };
      std::map<std::string, std::size_t> keep;
      for (std::size_t i = 0; i < accepted.size(); ++i) {
        const auto it = keep.find(accepted[i].source_id);
        if (it == keep.end()) {
          keep[accepted[i].source_id] = i;
          continue;
        }
        const NowPlayingState &held = accepted[it->second];
        const int mine = rank(accepted[i]), theirs = rank(held);
        bool take = mine > theirs;
        if (!take && mine == theirs) {
          const int64_t mine_since = started_at(accepted[i]);
          const int64_t theirs_since = started_at(held);
          take = mine_since > theirs_since;
          if (!take && mine_since == theirs_since) {
            // Windows enumerates these sessions in no stable order and the
            // same AUMID shares one audio level, so nothing else separates
            // them: stick to the session that is already on screen instead of
            // flipping on every poll. Windows also never reports when metadata
            // was last rewritten, so when the remembered key no longer matches
            // either session (a title rewrite), fall back to a deterministic
            // order rather than to enumeration order.
            const auto winner = dedupe_winner.find(accepted[i].source_id);
            const bool mine_is_winner =
                winner != dedupe_winner.end() && probe_key(accepted[i]) == winner->second;
            const bool held_is_winner =
                winner != dedupe_winner.end() && probe_key(held) == winner->second;
            if (!held_is_winner)
              take = mine_is_winner ||
                     (accepted[i].updated_at_ms > held.updated_at_ms) ||
                     (accepted[i].updated_at_ms == held.updated_at_ms &&
                      probe_key(accepted[i]) < probe_key(held));
          }
        }
        if (take)
          it->second = i;
      }
      std::vector<NowPlayingState> unique;
      unique.reserve(keep.size());
      for (const auto &entry : keep) {
        unique.push_back(accepted[entry.second]);
        dedupe_winner[accepted[entry.second].source_id] = probe_key(accepted[entry.second]);
      }
      accepted.swap(unique);
    }

    std::vector<std::string> gone;
    for (const auto &entry : probes)
      if (seen.find(entry.first) == seen.end())
        gone.push_back(entry.first);
    for (const auto &key : gone) {
      const auto it = probes.find(key);
      if (it == probes.end())
        continue;
      trace("candidate - " + it->second.label);
      const std::string source_id = it->second.source_id;
      probes.erase(it);
      // The cached spelling only describes a session that is still known; a
      // new video opened later must run its own lookup instead of inheriting
      // an old title.
      bool still_known = false;
      for (const auto &entry : probes)
        if (entry.second.source_id == source_id) {
          still_known = true;
          break;
        }
      if (!still_known) {
        canonical_titles.erase(source_id);
        logged_variants.erase(source_id);
        logged_window_titles.erase(source_id);
        dedupe_winner.erase(source_id);
      }
    }

    if (settings_changed && published && !published_source_id.empty()) {
      bool visible_allowed = false;
      for (const auto &c : accepted)
        if (c.source_id == published_source_id) {
          visible_allowed = true;
          break;
        }
      if (!visible_allowed) {
        selector.clear();
        trace("worker: filter/content changed, visible source rejected (selector cleared)");
      } else {
        trace("worker: filter/content changed, visible source still accepted");
      }
    }

    const auto decision = selector.update(accepted, steady_ms());

    const NowPlayingState *current = nullptr;
    for (const auto &c : accepted)
      if (c.valid && c.source_id == selector.current_source())
        current = &c;

    if (decision.changed) {
      if (decision.cleared) {
        trace("selector: clear (was " + selected_label + ")");
        selected_label.clear();
      } else {
        std::string label = decision.source_id;
        for (const auto &c : accepted)
          if (c.source_id == decision.source_id) {
            label = probe_label(c);
            break;
          }
        trace("selector: current " + label + " (" + decision.source_id + ")");
        selected_label = label;
      }
    }

    if (!current && !selector.current_source().empty()) {
      if (!logged_hold) {
        trace("selector: holds " + (selected_label.empty() ? selector.current_source() : selected_label) +
              " but it is not accepted this poll (accepted=" + std::to_string(accepted.size()) +
              ", selector='" + selector.current_source() + "')");
        logged_hold = true;
      }
    } else {
      logged_hold = false;
    }

    if (decision.cleared || (!current && selector.current_source().empty())) {
      std::lock_guard<std::mutex> lock(sd->mutex);
      const int64_t now = steady_ms();
      bool still_reported = false;
      for (const auto &c : accepted)
        if (c.valid && c.title == published_title && c.artist == published_artist) {
          still_reported = true;
          break;
        }
      // A browser drops its media session between two tracks and installs the
      // next one ~2.7 s later. Hiding at the stop grace would blink the overlay
      // off and on for that whole gap, so the frame is held for the pause grace
      // when the session vanished while the published track was still playing.
      // A track that is still reported (stopped or paused at its end), a
      // non-browser source, or a filter/content change hides immediately.
      HoldContext hold;
      hold.published = published;
      hold.published_web = published_web;
      hold.overlay_ready = sd->browser != nullptr;
      hold.still_reported = still_reported;
      hold.has_title = !published_title.empty();
      hold.same_settings = filter == visible_filter && content == visible_content;
      hold.last_playing_ms = last_playing_ms;
      hold.now_ms = now;
      hold.pause_grace_ms = selector.config().pause_grace_ms;
      const bool handoff = should_hold_frame(hold);
      if (handoff) {
        if (!logged_handoff) {
          trace("overlay: hold " + selected_label + " (session gone for " +
                std::to_string(now - last_playing_ms) + " ms)");
          logged_handoff = true;
        }
        // A scene activation inside the hold reloads the overlay page; give it
        // the frame that is still on screen instead of leaving it blank.
        if (force_publish && sd->browser && !last_full_json.empty()) {
          publish(sd, last_full_json, false);
          last_publish_ms = now;
          trace("overlay: republish " + selected_label + " (hold)");
        }
        empty_since_ms = 0;
        logged_empty = false;
      } else {
        if (published && sd->browser) {
          std::string reason = "current candidate not accepted";
          if (decision.cleared)
            reason = "selector cleared";
          else if (accepted.empty())
            reason = "accepted empty (selector holds '" + selector.current_source() + "')";
          publish(sd, "{}", true);
          trace("overlay: hide (" + reason + ", fade=" + std::to_string(options.fade_ms) + "ms)");
          published = false;
          published_web = false;
          published_title.clear();
          published_artist.clear();
          published_source_id.clear();
        }
        sd->last_json.clear();
        last_full_json.clear();
        last_publish_ms = 0;
        logged_handoff = false;

        if (empty_since_ms == 0)
          empty_since_ms = now;
        if (!logged_empty && now - empty_since_ms >= 5000) {
          blog(LOG_INFO, "[playing-right-now] no playable media detected yet (backend: %s)",
               sd->service ? sd->service->backend_name() : "none");
          logged_empty = true;
        }
      }
    } else if (!current) {
      // The selector is still holding the last source through its grace
      // period, but the platform already dropped the session (a tab closed,
      // or the player removed its session while a new page loads). Keep the
      // frame on screen instead of hiding it instantly and showing it again
      // a second later.
      empty_since_ms = 0;
      logged_empty = false;
    } else {
      empty_since_ms = 0;
      logged_empty = false;
      const int64_t now = steady_ms();
      if (published && current->title == published_title &&
          current->artist == published_artist && current->status == PlaybackStatus::Playing) {
        // Remember when the frame on screen was last a playing track, and the
        // filter that allowed it; see the hand-off hold below.
        last_playing_ms = now;
        visible_filter = filter;
        visible_content = content;
        logged_handoff = false;
      }
      if (options.artwork) {
        if (artwork_raw != current->artwork_uri || artwork_escaped.empty()) {
          artwork_raw = current->artwork_uri;
          artwork_escaped = json_escape(artwork_raw);
        }
      } else {
        artwork_raw.clear();
        artwork_escaped.clear();
      }
      const std::string json = build_state_json(*current, options, artwork_escaped);
      // Position and metadata age change on every poll; treating them as state
      // would push a browser event every 100 ms, which restarts theme
      // animations and floods the log. Only the visible identity counts as a
      // change; progress is refreshed by the heartbeat below.
      const std::string identity =
          build_state_json(*current, options, artwork_escaped, false);
      std::lock_guard<std::mutex> lock(sd->mutex);
      const bool heartbeat = last_publish_ms == 0 || now - last_publish_ms >= kRepublishMs;
      const bool state_changed = identity != sd->last_json;
      // The selector keeps the current source through the pause grace, so a
      // second paused tab of the same app can become "the candidate" while the
      // track on screen is still considered current. That stale metadata must
      // not replace the frame; it hides when the grace runs out instead.
      const bool stale_paused =
          published && !decision.changed && current->status == PlaybackStatus::Paused &&
          (current->title != published_title || current->artist != published_artist);
      // A browser reload that happens while a stale paused candidate is held
      // still has to get the frame back; republish the identity already on
      // screen instead of the foreign track.
      if (stale_paused && force_publish && sd->browser && !last_full_json.empty()) {
        publish(sd, last_full_json, false);
        last_publish_ms = now;
        trace("overlay: republish " + selected_label);
      }
      if (!stale_paused && (state_changed || force_publish || heartbeat) && sd->browser) {
        const bool was_published = published;
        publish(sd, json, false);
        // The exact frame the overlay received, with the position the plugin
        // computed; this is what a timing complaint has to be measured against.
        trace("overlay: frame pos=" + std::to_string(current->position_ms) + "/" +
              std::to_string(current->duration_ms) + " status=" +
              status_to_string(current->status));        sd->last_json = identity;
        last_full_json = json;
        last_publish_ms = now;
        published = true;
        published_web = !current->web_host.empty() ||
                        is_browser_app(current->app_name + " " + current->app_id + " " +
                                       current->source_id);
        published_source_id = current->source_id;
        published_title = current->title;
        published_artist = current->artist;
        if (current->status == PlaybackStatus::Playing) {
          last_playing_ms = now;
          visible_filter = filter;
          visible_content = content;
        }
        selected_label = probe_label(*current);
        if (!was_published) {
          trace("overlay: show " + selected_label + " status=" +
                std::string(status_to_string(current->status)) + " fade=" +
                std::to_string(options.fade_ms) + "ms");
        } else if (state_changed) {
          trace("overlay: update " + selected_label + " status=" +
                std::string(status_to_string(current->status)));
        } else if (force_publish) {
          trace("overlay: republish " + selected_label);
        }
        if (!logged_first) {
          blog(LOG_INFO, "[playing-right-now] overlay publishes '%s' (%s)", current->title.c_str(),
               current->app_name.empty() ? current->source_id.c_str() : current->app_name.c_str());
          logged_first = true;
        }
      }
    }

    for (int i = 0; i < interval && !sd->stop.load(); i += 20)
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

void ensure_browser(SourceData *sd)
{
  if (sd->browser)
    return;

  if (sd->theme_url.empty()) {
    blog(LOG_WARNING, "[playing-right-now] overlay theme URL is empty; the source will render nothing");
  } else {
    blog(LOG_INFO, "[playing-right-now] overlay theme: %s", sd->theme_url.c_str());
  }

  obs_data_t *settings = obs_data_create();
  obs_data_set_string(settings, "url", sd->theme_url.c_str());
  obs_data_set_int(settings, "width", sd->width);
  obs_data_set_int(settings, "height", sd->height);
  obs_data_set_int(settings, "fps", 30);
  obs_data_set_bool(settings, "is_local_file", false);
  obs_data_set_bool(settings, "shutdown", false);
  obs_data_set_bool(settings, "restart_when_active", false);

  sd->browser = obs_source_create_private("browser_source", "playing_right_now_overlay", settings);
  obs_data_release(settings);

  if (!sd->browser) {
    blog(LOG_WARNING, "[playing-right-now] obs-browser is not available; overlay will be empty");
    return;
  }

  // A private browser source is not part of any scene, so OBS never marks it
  // as showing. obs-browser then tells CEF `WasHidden(true)` and the windowless
  // renderer stops producing frames, leaving the overlay blank forever. Hold a
  // showing reference for as long as we own the browser: frames are only
  // requested from our render callback, so this costs nothing while hidden.
  obs_source_inc_showing(sd->browser);
  sd->browser_showing = true;
}

void *create(obs_data_t *settings, obs_source_t *source)
{
  SourceData *sd = new SourceData();
  sd->context = source;
  sd->service = with_extension(with_http_adapters(create_detection_service()));
  sd->theme = obs_data_get_string(settings, SETTING_THEME);
  sd->size = obs_data_get_string(settings, SETTING_SIZE);
  if (sd->size.empty())
    sd->size = kDefaultSize;
  const Dimensions dims = dimensions_for(sd->size);
  sd->width = dims.width;
  sd->height = dims.height;
  sd->content = obs_data_get_string(settings, SETTING_CONTENT);
  if (sd->content.empty())
    sd->content = kDefaultContent;
  sd->source_filter = obs_data_get_string(settings, SETTING_SOURCE_FILTER);
  sd->poll_interval = static_cast<int32_t>(obs_data_get_int(settings, SETTING_POLL_INTERVAL));
  if (sd->poll_interval <= 0)
    sd->poll_interval = kDefaultPollMs;

  sd->options.artwork = obs_data_get_bool(settings, SETTING_SHOW_ARTWORK);
  sd->options.album = obs_data_get_bool(settings, SETTING_SHOW_ALBUM);
  sd->options.source = obs_data_get_bool(settings, SETTING_SHOW_SOURCE);
  sd->options.status = obs_data_get_bool(settings, SETTING_SHOW_STATUS);
  sd->options.progress = obs_data_get_bool(settings, SETTING_SHOW_PROGRESS);
  sd->options.fade_ms = read_fade(settings);
  sd->options.anchor = read_anchor(settings);

  sd->theme_url = resolve_theme_with_fallback(sd->theme);
  ensure_browser(sd);

  if (sd->service) {
    if (sd->service->start()) {
      blog(LOG_INFO, "[playing-right-now] detection backend: %s", sd->service->backend_name());
      sd->worker = std::thread(worker_loop, sd);
    } else {
      blog(LOG_WARNING, "[playing-right-now] %s backend failed to start", sd->service->backend_name());
    }
  }
  return sd;
}

void destroy(void *data)
{
  SourceData *sd = static_cast<SourceData *>(data);
  sd->stop.store(true);
  if (sd->worker.joinable())
    sd->worker.join();
  if (sd->service)
    sd->service->stop();
  if (sd->browser) {
    if (sd->browser_showing) {
      obs_source_dec_showing(sd->browser);
      sd->browser_showing = false;
    }
    obs_source_release(sd->browser);
    sd->browser = nullptr;
  }
  delete sd;
}

void update(void *data, obs_data_t *settings)
{
  SourceData *sd = static_cast<SourceData *>(data);
  std::lock_guard<std::mutex> lock(sd->mutex);

  const std::string theme = obs_data_get_string(settings, SETTING_THEME);
  if (theme != sd->theme) {
    sd->theme = theme;
    sd->theme_url = resolve_theme_with_fallback(theme);
    if (sd->browser) {
      obs_data_t *browser_settings = obs_source_get_settings(sd->browser);
      obs_data_set_string(browser_settings, "url", sd->theme_url.c_str());
      obs_source_update(sd->browser, browser_settings);
      obs_data_release(browser_settings);
    }
  }

  const std::string size = obs_data_get_string(settings, SETTING_SIZE);
  if (size != sd->size) {
    sd->size = size.empty() ? kDefaultSize : size;
    const Dimensions dims = dimensions_for(sd->size);
    sd->width = dims.width;
    sd->height = dims.height;
    if (sd->browser) {
      obs_data_t *browser_settings = obs_source_get_settings(sd->browser);
      obs_data_set_int(browser_settings, "width", sd->width);
      obs_data_set_int(browser_settings, "height", sd->height);
      obs_source_update(sd->browser, browser_settings);
      obs_data_release(browser_settings);
    }
  }

  sd->source_filter = obs_data_get_string(settings, SETTING_SOURCE_FILTER);
  sd->content = obs_data_get_string(settings, SETTING_CONTENT);
  if (sd->content.empty())
    sd->content = kDefaultContent;
  sd->poll_interval = static_cast<int32_t>(obs_data_get_int(settings, SETTING_POLL_INTERVAL));
  if (sd->poll_interval <= 0)
    sd->poll_interval = kDefaultPollMs;

  sd->options.artwork = obs_data_get_bool(settings, SETTING_SHOW_ARTWORK);
  sd->options.album = obs_data_get_bool(settings, SETTING_SHOW_ALBUM);
  sd->options.source = obs_data_get_bool(settings, SETTING_SHOW_SOURCE);
  sd->options.status = obs_data_get_bool(settings, SETTING_SHOW_STATUS);
  sd->options.progress = obs_data_get_bool(settings, SETTING_SHOW_PROGRESS);
  sd->options.fade_ms = read_fade(settings);
  sd->options.anchor = read_anchor(settings);

  // Force a republish with the new options on the next worker tick.
  sd->last_json.clear();
}

void get_defaults(obs_data_t *settings)
{
  obs_data_set_default_string(settings, SETTING_THEME, kDefaultTheme);
  obs_data_set_default_string(settings, SETTING_SIZE, kDefaultSize);
  obs_data_set_default_string(settings, SETTING_ANCHOR, kDefaultAnchor);
  obs_data_set_default_string(settings, SETTING_CONTENT, kDefaultContent);
  obs_data_set_default_int(settings, SETTING_FADE, kDefaultFadeMs);
  obs_data_set_default_string(settings, SETTING_SOURCE_FILTER, "");
  obs_data_set_default_int(settings, SETTING_POLL_INTERVAL, kDefaultPollMs);
  obs_data_set_default_bool(settings, SETTING_SHOW_ARTWORK, true);
  obs_data_set_default_bool(settings, SETTING_SHOW_ALBUM, true);
  obs_data_set_default_bool(settings, SETTING_SHOW_SOURCE, true);
  obs_data_set_default_bool(settings, SETTING_SHOW_STATUS, true);
  obs_data_set_default_bool(settings, SETTING_SHOW_PROGRESS, true);
}

obs_properties_t *get_properties(void *data)
{
  SourceData *sd = static_cast<SourceData *>(data);
  obs_properties_t *props = obs_properties_create();

  const std::string current_theme = sd ? sd->theme : std::string(kDefaultTheme);
  obs_property_t *theme = obs_properties_add_list(props, SETTING_THEME, obs_module_text("Theme"),
                                                  OBS_COMBO_TYPE_LIST,
                                                  OBS_COMBO_FORMAT_STRING);
  const auto themes = available_themes();
  for (const auto &name : themes)
    obs_property_list_add_string(theme, theme_label(name).c_str(), name.c_str());
  // Keep a theme that came from an older configuration (a URL or a path) visible
  // instead of silently resetting it to the first entry of the list.
  if (!current_theme.empty() &&
      std::find(themes.begin(), themes.end(), current_theme) == themes.end())
    obs_property_list_add_string(theme, obs_module_text("ThemeCustom"), current_theme.c_str());

  obs_property_t *size = obs_properties_add_list(props, SETTING_SIZE,
                                                 obs_module_text("OverlaySize"),
                                                 OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
  obs_property_list_add_string(size, obs_module_text("SizeSmall"), "small");
  obs_property_list_add_string(size, obs_module_text("SizeMedium"), "medium");
  obs_property_list_add_string(size, obs_module_text("SizeLarge"), "large");

  obs_property_t *anchor = obs_properties_add_list(
      props, SETTING_ANCHOR, obs_module_text("Anchor"), OBS_COMBO_TYPE_LIST,
      OBS_COMBO_FORMAT_STRING);
  obs_property_list_add_string(anchor, obs_module_text("AnchorTopLeft"), "top-left");
  obs_property_list_add_string(anchor, obs_module_text("AnchorTop"), "top");
  obs_property_list_add_string(anchor, obs_module_text("AnchorTopRight"), "top-right");
  obs_property_list_add_string(anchor, obs_module_text("AnchorLeft"), "left");
  obs_property_list_add_string(anchor, obs_module_text("AnchorCenter"), "center");
  obs_property_list_add_string(anchor, obs_module_text("AnchorRight"), "right");
  obs_property_list_add_string(anchor, obs_module_text("AnchorBottomLeft"), "bottom-left");
  obs_property_list_add_string(anchor, obs_module_text("AnchorBottom"), "bottom");
  obs_property_list_add_string(anchor, obs_module_text("AnchorBottomRight"), "bottom-right");

  obs_property_t *content = obs_properties_add_list(
      props, SETTING_CONTENT, obs_module_text("Content"), OBS_COMBO_TYPE_LIST,
      OBS_COMBO_FORMAT_STRING);
  obs_property_list_add_string(content, obs_module_text("ContentMusic"), "music");
  obs_property_list_add_string(content, obs_module_text("ContentAll"), "all");

  obs_property_t *apps = obs_properties_add_list(props, SETTING_SOURCE_FILTER,
                                                 obs_module_text("AppFilter"),
                                                 OBS_COMBO_TYPE_LIST,
                                                 OBS_COMBO_FORMAT_STRING);
  const char *const kBrowserFilter = "chrome,chromium,msedge,edge,firefox,opera,brave,vivaldi,safari";
  const char *const kPlayerFilter =
      "foobar,musicbee,aimp,winamp,mpc,qobuz,tidal,deezer,amazon music,yandex,plex,strawberry,"
      "clementine,groove,wmplayer";
  obs_property_list_add_string(apps, obs_module_text("AppAll"), "");
  obs_property_list_add_string(apps, obs_module_text("AppSpotify"), "spotify");
  obs_property_list_add_string(apps, obs_module_text("AppVlc"), "vlc");
  obs_property_list_add_string(apps, obs_module_text("AppBrowsers"), kBrowserFilter);
  obs_property_list_add_string(apps, obs_module_text("AppPlayers"), kPlayerFilter);
  if (sd && !sd->source_filter.empty() && sd->source_filter != kBrowserFilter &&
      sd->source_filter != kPlayerFilter && sd->source_filter != "spotify" &&
      sd->source_filter != "vlc")
    obs_property_list_add_string(apps, obs_module_text("AppCustom"),
                                 sd->source_filter.c_str());

  obs_property_t *fade = obs_properties_add_list(props, SETTING_FADE,
                                                 obs_module_text("Fade"), OBS_COMBO_TYPE_LIST,
                                                 OBS_COMBO_FORMAT_INT);
  obs_property_list_add_int(fade, obs_module_text("FadeNone"), 0);
  obs_property_list_add_int(fade, obs_module_text("FadeSmooth"), kDefaultFadeMs);
  obs_property_list_add_int(fade, obs_module_text("FadeSlow"), 1000);
  const int32_t current_fade = sd ? sd->options.fade_ms : kDefaultFadeMs;
  if (current_fade != 0 && current_fade != kDefaultFadeMs && current_fade != 1000) {
    char label[64];
    snprintf(label, sizeof(label), "%s (%d ms)", obs_module_text("FadeCustom"), current_fade);
    obs_property_list_add_int(fade, label, current_fade);
  }

  obs_property_t *poll = obs_properties_add_list(props, SETTING_POLL_INTERVAL,
                                                 obs_module_text("PollInterval"),
                                                 OBS_COMBO_TYPE_LIST,
                                                 OBS_COMBO_FORMAT_INT);
  obs_property_list_add_int(poll, obs_module_text("PollFast"), 100);
  obs_property_list_add_int(poll, obs_module_text("PollNormal"), kDefaultPollMs);
  obs_property_list_add_int(poll, obs_module_text("PollEconomical"), 500);
  const int32_t current_poll = sd ? sd->poll_interval : kDefaultPollMs;
  if (current_poll != 100 && current_poll != kDefaultPollMs && current_poll != 500) {
    char label[64];
    snprintf(label, sizeof(label), "%s (%d ms)", obs_module_text("PollCustom"), current_poll);
    obs_property_list_add_int(poll, label, current_poll);
  }

  obs_properties_add_bool(props, SETTING_SHOW_ARTWORK, obs_module_text("ShowArtwork"));
  obs_properties_add_bool(props, SETTING_SHOW_ALBUM, obs_module_text("ShowAlbum"));
  obs_properties_add_bool(props, SETTING_SHOW_SOURCE, obs_module_text("ShowSource"));
  obs_properties_add_bool(props, SETTING_SHOW_STATUS, obs_module_text("ShowStatus"));
  obs_properties_add_bool(props, SETTING_SHOW_PROGRESS, obs_module_text("ShowProgress"));

  if (sd && sd->service)
    obs_properties_add_text(props, "backend_info", sd->service->backend_name(), OBS_TEXT_INFO);
  return props;
}

void activate(void *data)
{
  SourceData *sd = static_cast<SourceData *>(data);
  // The browser page may have loaded while the source was hidden; ask the
  // worker to re-send the current state even if nothing changed.
  sd->republish.store(true);
}

void video_render(void *data, gs_effect_t *effect)
{
  SourceData *sd = static_cast<SourceData *>(data);
  if (sd->browser)
    obs_source_video_render(sd->browser);
  (void)effect;
}

uint32_t get_width(void *data)
{
  SourceData *sd = static_cast<SourceData *>(data);
  return sd && sd->width > 0 ? static_cast<uint32_t>(sd->width) : 640;
}

uint32_t get_height(void *data)
{
  SourceData *sd = static_cast<SourceData *>(data);
  return sd && sd->height > 0 ? static_cast<uint32_t>(sd->height) : 180;
}

struct SourceInfo {
  const char *id;
  void (*get_defaults)(obs_data_t *);
  obs_properties_t *(*get_properties)(void *);
  void (*update)(void *, obs_data_t *);
  void (*destroy)(void *);
  void *(*create)(obs_data_t *, obs_source_t *);
  void (*video_render)(void *, gs_effect_t *);
  void (*activate)(void *);
  uint32_t (*get_width)(void *);
  uint32_t (*get_height)(void *);
};

const SourceInfo kInfo = {"playing_right_now", get_defaults, get_properties, update,
                          destroy,           create,       video_render,   activate,
                          get_width,         get_height};

obs_source_info build_info()
{
  obs_source_info info = {};
  info.id = kInfo.id;
  info.type = OBS_SOURCE_TYPE_INPUT;
  info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_DO_NOT_DUPLICATE;
  info.get_name = source_name;
  info.get_defaults = kInfo.get_defaults;
  info.get_properties = kInfo.get_properties;
  info.update = kInfo.update;
  info.destroy = kInfo.destroy;
  info.create = kInfo.create;
  info.video_render = kInfo.video_render;
  info.activate = kInfo.activate;
  info.get_width = kInfo.get_width;
  info.get_height = kInfo.get_height;
  return info;
}

} // namespace

bool register_nowplaying_source()
{
  static bool registered = false;
  if (registered)
    return true;
  obs_source_info info = build_info();
  obs_register_source(&info);
  registered = true;
  return true;
}

} // namespace prn
