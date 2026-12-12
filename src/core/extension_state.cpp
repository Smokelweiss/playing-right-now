/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/extension_state.hpp"

#include "core/json_lite.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace prn {

namespace {

constexpr int64_t kStaleMs = 6000;
constexpr int64_t kExtrapolateCapMs = 4000;

// Age of a file relative to the file clock. `file_time_type` has no portable
// to_sys() on MSVC, and mixing it with system_clock would be wrong anyway: the
// gap between two file timestamps is the only thing that matters here.
int64_t file_age_ms(const std::filesystem::file_time_type &time)
{
  using namespace std::chrono;
  const auto age = std::filesystem::file_time_type::clock::now() - time;
  return duration_cast<milliseconds>(age).count();
}

std::string env_string(const char *name)
{
#ifdef _MSC_VER
  char *buffer = nullptr;
  size_t length = 0;
  if (_dupenv_s(&buffer, &length, name) == 0 && buffer) {
    std::string value(buffer);
    std::free(buffer);
    return value;
  }
  return {};
#else
  const char *value = std::getenv(name);
  return value ? std::string(value) : std::string();
#endif
}

std::string lookupable_artwork(const std::string &uri)
{
  if (uri.rfind("data:", 0) == 0 || uri.rfind("http://", 0) == 0 ||
      uri.rfind("https://", 0) == 0 || uri.rfind("file://", 0) == 0)
    return uri;
  // blob:/chrome-extension: URLs only resolve inside the browser process.
  return {};
}

bool same_track(const NowPlayingState &a, const NowPlayingState &b)
{
  auto fold = [](std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    return text;
  };
  return fold(a.title) == fold(b.title) && fold(a.artist) == fold(b.artist);
}

class ExtensionService final : public DetectionService {
 public:
  explicit ExtensionService(std::unique_ptr<DetectionService> primary)
      : primary_(std::move(primary))
  {
  }

  ~ExtensionService() override { stop(); }

  bool start() override { return primary_ && primary_->start(); }

  void stop() override
  {
    if (primary_)
      primary_->stop();
  }

  std::vector<NowPlayingState> poll(int64_t now_ms) override
  {
    std::vector<NowPlayingState> states;
    if (primary_) {
      auto primary_states = primary_->poll(now_ms);
      states.insert(states.end(), std::make_move_iterator(primary_states.begin()),
                    std::make_move_iterator(primary_states.end()));
    }

    if (auto st = read_state(now_ms); st.valid) {
      // The OS usually sees the same browser session; the system session has
      // artwork and audio level, so it wins. Page-only signals (host and
      // category) are carried over onto it instead of being dropped, otherwise
      // music detection would lose the exact URL as soon as both agree.
      auto same = std::find_if(
          states.begin(), states.end(),
          [&](const NowPlayingState &other) { return same_track(other, st); });
      if (same == states.end()) {
        states.push_back(std::move(st));
      } else {
        if (same->web_host.empty())
          same->web_host = std::move(st.web_host);
        if (same->genre.empty())
          same->genre = std::move(st.genre);
      }
    }
    return states;
  }

  const char *backend_name() const override
  {
    return primary_ ? primary_->backend_name() : "browser extension";
  }

 private:
  std::unique_ptr<DetectionService> primary_;
  std::mutex mutex_;
  std::filesystem::file_time_type cached_mtime_{};
  bool cached_parsed_{false};
  bool cached_valid_{false};
  NowPlayingState cached_;

  NowPlayingState read_state(int64_t now_ms)
  {
    std::lock_guard<std::mutex> lock(mutex_);

    const std::string path = extension_state_path();
    if (path.empty())
      return {};

    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (ec)
      return {};

    if (!cached_parsed_ || mtime != cached_mtime_) {
      std::ifstream file(path, std::ios::binary);
      if (!file)
        return {};
      std::string text((std::istreambuf_iterator<char>(file)),
                       std::istreambuf_iterator<char>());

      jsonlite::Value root;
      if (!jsonlite::parse(text, root) || !root.is_object()) {
        cached_parsed_ = false;
        cached_valid_ = false;
        return {};
      }

      cached_mtime_ = mtime;
      cached_parsed_ = true;
      cached_valid_ = false;
      cached_ = {};

      const std::string status = root.get_string("status");
      if (status.empty() || status == "none" || status == "stopped")
        return {};

      NowPlayingState st;
      st.kind = SourceKind::Extension;
      st.title = root.get_string("title");
      st.artist = root.get_string("artist");
      st.album = root.get_string("album");
      st.artwork_uri = lookupable_artwork(root.get_string("artwork"));
      st.status = status_from_string(status);
      st.position_ms = static_cast<int64_t>(root.get_number("positionMs"));
      st.duration_ms = static_cast<int64_t>(root.get_number("durationMs"));
      st.app_name = root.get_string("appName");
      st.app_id = root.get_string("appId");
      st.web_host = st.app_id;
      // The content script reports the page category (e.g. "Music") when the
      // site publishes one; it is stored in `genre` so the music filter can
      // use it without another state field.
      st.genre = root.get_string("category");
      st.source_id = "extension:" +
                     (st.app_id.empty() ? st.app_name : st.app_id);
      st.confidence = 0.8;

      if (!st.has_media() || st.position_ms < 0)
        return {};

      cached_ = st;
      cached_valid_ = true;
    }

    if (!cached_valid_)
      return {};

    // Freshness comes from the state file's mtime, measured against the file
    // clock that produced it. updatedAtMs inside the file is the host process
    // clock and is deliberately ignored: plugin and host may run in different
    // clock domains (or on a different machine in a future sync scenario).
    int64_t age = file_age_ms(cached_mtime_);
    if (age < 0)
      age = 0;
    if (age > kStaleMs)
      return {};

    NowPlayingState st = cached_;
    st.updated_at_ms = now_ms;
    // While the state is fresh the host keeps rewriting it, so extrapolating
    // further than one staleness window would overshoot the real position.
    if (st.status == PlaybackStatus::Playing && st.position_ms >= 0) {
      st.position_ms += std::min(age, kExtrapolateCapMs);
    }
    if (st.duration_ms > 0 && st.position_ms > st.duration_ms)
      st.position_ms = st.duration_ms;

    st.valid = true;
    return st;
  }
};

} // namespace

std::string extension_state_path()
{
#ifdef _WIN32
  std::string base = env_string("LOCALAPPDATA");
  if (base.empty())
    base = env_string("APPDATA");
  if (base.empty())
    return {};
  return (std::filesystem::path(base) / "playing-right-now" /
          "extension-state.json")
      .string();
#elif __APPLE__
  const std::string home = env_string("HOME");
  if (home.empty())
    return {};
  return (std::filesystem::path(home) / "Library" / "Application Support" /
          "playing-right-now" / "extension-state.json")
      .string();
#else
  std::string base = env_string("XDG_STATE_HOME");
  if (base.empty()) {
    const std::string home = env_string("HOME");
    if (home.empty())
      return {};
    base = (std::filesystem::path(home) / ".local" / "state").string();
  }
  return (std::filesystem::path(base) / "playing-right-now" /
          "extension-state.json")
      .string();
#endif
}

std::unique_ptr<DetectionService> with_extension(
    std::unique_ptr<DetectionService> primary)
{
  return std::make_unique<ExtensionService>(std::move(primary));
}

} // namespace prn
