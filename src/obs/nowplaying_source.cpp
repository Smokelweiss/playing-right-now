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
#include "core/extension_state.hpp"
#include "core/filter.hpp"
#include "core/selector.hpp"
#include "platform_interface.hpp"

#include <obs-module.h>
#include <util/bmem.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define SETTING_THEME "theme"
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
constexpr const char *kDefaultTheme = "default";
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

struct OverlayOptions {
  bool artwork{true};
  bool album{true};
  bool source{true};
  bool status{true};
  bool progress{true};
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
  std::string source_filter;
  std::string theme_url;
  OverlayOptions options;
  int32_t poll_interval{kDefaultPollMs};
  bool browser_showing{false};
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
                             const std::string &escaped_artwork)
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

  j += ",\"positionMs\":" + std::to_string(st.position_ms > 0 ? st.position_ms : 0);
  j += ",\"durationMs\":" + std::to_string(st.duration_ms > 0 ? st.duration_ms : 0);
  j += ",\"updatedAtMs\":" + std::to_string(st.updated_at_ms);
  j += std::string(",\"options\":{\"artwork\":") + (opt.artwork ? "true" : "false");
  j += std::string(",\"album\":") + (opt.album ? "true" : "false");
  j += std::string(",\"source\":") + (opt.source ? "true" : "false");
  j += std::string(",\"status\":") + (opt.status ? "true" : "false");
  j += std::string(",\"progress\":") + (opt.progress ? "true" : "false") + "}";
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

// ---------------------------------------------------------------------------
// Overlay plumbing
// ---------------------------------------------------------------------------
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
  bool logged_first = false;
  bool logged_empty = false;
  int64_t last_publish_ms = 0;
  int64_t empty_since_ms = 0;
  std::string artwork_raw;
  std::string artwork_escaped;

  while (!sd->stop.load()) {
    const bool force_publish = sd->republish.exchange(false);
    OverlayOptions options;
    std::string filter;
    int32_t interval;
    {
      std::lock_guard<std::mutex> lock(sd->mutex);
      options = sd->options;
      filter = sd->source_filter;
      interval = sd->poll_interval;
    }

    const auto candidates = sd->service->poll(steady_ms());

    std::vector<NowPlayingState> accepted;
    accepted.reserve(candidates.size());
    for (const auto &c : candidates)
      if (c.valid && source_matches(c, filter))
        accepted.push_back(c);

    const auto decision = selector.update(accepted, steady_ms());

    const NowPlayingState *current = nullptr;
    for (const auto &c : accepted)
      if (c.valid && c.source_id == selector.current_source())
        current = &c;

    if (decision.cleared || !current) {
      std::lock_guard<std::mutex> lock(sd->mutex);
      if (published && sd->browser) {
        publish(sd, "{}", true);
        published = false;
      }
      sd->last_json.clear();
      last_publish_ms = 0;

      const int64_t now = steady_ms();
      if (empty_since_ms == 0)
        empty_since_ms = now;
      if (!logged_empty && now - empty_since_ms >= 5000) {
        blog(LOG_INFO, "[playing-right-now] no playable media detected yet (backend: %s)",
             sd->service ? sd->service->backend_name() : "none");
        logged_empty = true;
      }
    } else {
      empty_since_ms = 0;
      logged_empty = false;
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
      std::lock_guard<std::mutex> lock(sd->mutex);
      const int64_t now = steady_ms();
      const bool heartbeat = last_publish_ms == 0 || now - last_publish_ms >= kRepublishMs;
      if ((json != sd->last_json || force_publish || heartbeat) && sd->browser) {
        publish(sd, json, false);
        sd->last_json = json;
        last_publish_ms = now;
        published = true;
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
  obs_data_set_int(settings, "width", 1920);
  obs_data_set_int(settings, "height", 1080);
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
  sd->source_filter = obs_data_get_string(settings, SETTING_SOURCE_FILTER);
  sd->poll_interval = static_cast<int32_t>(obs_data_get_int(settings, SETTING_POLL_INTERVAL));
  if (sd->poll_interval <= 0)
    sd->poll_interval = kDefaultPollMs;

  sd->options.artwork = obs_data_get_bool(settings, SETTING_SHOW_ARTWORK);
  sd->options.album = obs_data_get_bool(settings, SETTING_SHOW_ALBUM);
  sd->options.source = obs_data_get_bool(settings, SETTING_SHOW_SOURCE);
  sd->options.status = obs_data_get_bool(settings, SETTING_SHOW_STATUS);
  sd->options.progress = obs_data_get_bool(settings, SETTING_SHOW_PROGRESS);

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

  sd->source_filter = obs_data_get_string(settings, SETTING_SOURCE_FILTER);
  sd->poll_interval = static_cast<int32_t>(obs_data_get_int(settings, SETTING_POLL_INTERVAL));
  if (sd->poll_interval <= 0)
    sd->poll_interval = kDefaultPollMs;

  sd->options.artwork = obs_data_get_bool(settings, SETTING_SHOW_ARTWORK);
  sd->options.album = obs_data_get_bool(settings, SETTING_SHOW_ALBUM);
  sd->options.source = obs_data_get_bool(settings, SETTING_SHOW_SOURCE);
  sd->options.status = obs_data_get_bool(settings, SETTING_SHOW_STATUS);
  sd->options.progress = obs_data_get_bool(settings, SETTING_SHOW_PROGRESS);

  // Force a republish with the new options on the next worker tick.
  sd->last_json.clear();
}

void get_defaults(obs_data_t *settings)
{
  obs_data_set_default_string(settings, SETTING_THEME, kDefaultTheme);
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
  obs_properties_t *props = obs_properties_create();
  obs_properties_add_text(props, SETTING_THEME, obs_module_text("Theme"), OBS_TEXT_DEFAULT);
  obs_properties_add_text(props, SETTING_SOURCE_FILTER, obs_module_text("SourceFilter"), OBS_TEXT_DEFAULT);
  obs_properties_add_int_slider(props, SETTING_POLL_INTERVAL, obs_module_text("PollInterval"), 50, 2000, 50);
  obs_properties_add_bool(props, SETTING_SHOW_ARTWORK, obs_module_text("ShowArtwork"));
  obs_properties_add_bool(props, SETTING_SHOW_ALBUM, obs_module_text("ShowAlbum"));
  obs_properties_add_bool(props, SETTING_SHOW_SOURCE, obs_module_text("ShowSource"));
  obs_properties_add_bool(props, SETTING_SHOW_STATUS, obs_module_text("ShowStatus"));
  obs_properties_add_bool(props, SETTING_SHOW_PROGRESS, obs_module_text("ShowProgress"));

  if (data) {
    SourceData *sd = static_cast<SourceData *>(data);
    if (sd->service)
      obs_properties_add_text(props, "backend_info", sd->service->backend_name(), OBS_TEXT_INFO);
  }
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
  const uint32_t width = sd->browser ? obs_source_get_width(sd->browser) : 0;
  return width ? width : 1920;
}

uint32_t get_height(void *data)
{
  SourceData *sd = static_cast<SourceData *>(data);
  const uint32_t height = sd->browser ? obs_source_get_height(sd->browser) : 0;
  return height ? height : 1080;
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
