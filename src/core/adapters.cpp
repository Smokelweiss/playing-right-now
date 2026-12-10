/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/adapters.hpp"

#include "core/http_client.hpp"
#include "core/json_lite.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace prn {

namespace {

constexpr int64_t kProbeIntervalMs = 1500;
constexpr int kProbeTimeoutMs = 250;

int64_t steady_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string lower_copy(std::string text)
{
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return text;
}

std::string strip_extension(std::string name)
{
  const size_t slash = name.find_last_of("/\\");
  if (slash != std::string::npos)
    name.erase(0, slash + 1);
  const size_t dot = name.find_last_of('.');
  if (dot != std::string::npos && dot > 0)
    name.erase(dot);
  return name;
}

NowPlayingState make_adapter_state(const std::string &id,
                                    const std::string &app_name, int64_t now_ms)
{
  NowPlayingState st;
  st.kind = SourceKind::HttpAdapter;
  st.source_id = id;
  st.app_id = id;
  st.app_name = app_name;
  st.updated_at_ms = now_ms;
  st.confidence = 0.7;
  return st;
}

// ---------------------------------------------------------------------------
// Adapters
// ---------------------------------------------------------------------------
struct AdapterResult {
  bool found{false};
  NowPlayingState state;
};

enum class AdapterKind { Vlc, Mpc, Beefweb };

AdapterResult probe_vlc(const std::string &url, int64_t now_ms)
{
  AdapterResult out;
  const HttpResult http = http_get(url, kProbeTimeoutMs);
  if (!http.ok())
    return out;

  jsonlite::Value root;
  if (!jsonlite::parse(http.body, root) || !root.is_object())
    return out;

  const std::string playback = root.get_string("state");
  if (playback == "stopped" || playback.empty())
    return out;

  const jsonlite::Value *info = root.get("information");
  const jsonlite::Value *category = info ? info->get("category") : nullptr;
  const jsonlite::Value *meta = category ? category->get("meta") : nullptr;
  if (!meta && category)
    meta = category->get("Meta");

  NowPlayingState st = make_adapter_state("adapter:vlc", "VLC media player", now_ms);
  if (meta) {
    st.title = meta->get_string("title");
    st.artist = meta->get_string("artist");
    st.album = meta->get_string("album");
    st.album_artist = meta->get_string("albumArtist");
    st.genre = meta->get_string("genre");
    if (st.title.empty())
      st.title = meta->get_string("filename");
  }
  if (st.title.empty())
    return out;

  st.status = playback == "playing" ? PlaybackStatus::Playing : PlaybackStatus::Paused;
  const double position = root.get_number("time");
  const double length = root.get_number("length");
  if (length > 0)
    st.duration_ms = static_cast<int64_t>(length * 1000.0);
  if (position > 0)
    st.position_ms = static_cast<int64_t>(position * 1000.0);
  st.valid = true;
  out.found = true;
  out.state = std::move(st);
  return out;
}

AdapterResult probe_mpc(const std::string &url, int64_t now_ms)
{
  AdapterResult out;
  const HttpResult http = http_get(url, kProbeTimeoutMs);
  if (!http.ok())
    return out;

  jsonlite::Value root;
  if (!jsonlite::parse(http.body, root) || !root.is_object())
    return out;

  const int state = static_cast<int>(root.get_number("state"));
  if (state == 0)
    return out;

  const std::string file = root.get_string("file");
  if (file.empty())
    return out;

  NowPlayingState st = make_adapter_state("adapter:mpc", "MPC-HC", now_ms);
  st.title = strip_extension(file);
  if (st.title.empty())
    return out;

  st.status = state == 2 ? PlaybackStatus::Playing : PlaybackStatus::Paused;
  const double position = root.get_number("position");
  const double duration = root.get_number("duration");
  if (duration > 0)
    st.duration_ms = static_cast<int64_t>(duration);
  if (position > 0)
    st.position_ms = static_cast<int64_t>(position);
  st.rate = root.get_number("rate") > 0 ? root.get_number("rate") : 1.0;
  st.valid = true;
  out.found = true;
  out.state = std::move(st);
  return out;
}

AdapterResult probe_beefweb(const std::string &url, int64_t now_ms)
{
  AdapterResult out;
  const HttpResult http = http_get(url, kProbeTimeoutMs);
  if (!http.ok())
    return out;

  jsonlite::Value root;
  if (!jsonlite::parse(http.body, root) || !root.is_object())
    return out;

  const jsonlite::Value *player = root.get("player");
  if (!player)
    return out;

  const std::string playback = player->get_string("playbackState");
  if (playback == "stopped" || playback.empty())
    return out;

  const jsonlite::Value *item = player->get("activeItem");
  if (!item)
    return out;

  const auto columns = item->get_string_array("columns");
  if (columns.empty())
    return out;

  NowPlayingState st = make_adapter_state("adapter:beefweb", "foobar2000", now_ms);
  if (columns.size() >= 3) {
    st.artist = columns[0];
    st.title = columns[1];
    st.album = columns[2];
  } else if (columns.size() >= 2) {
    st.artist = columns[0];
    st.title = columns[1];
  } else {
    st.title = columns[0];
  }
  if (st.title.empty())
    return out;

  st.status = playback == "playing" ? PlaybackStatus::Playing : PlaybackStatus::Paused;
  const double position = item->get_number("position");
  const double duration = item->get_number("duration");
  if (duration > 0)
    st.duration_ms = static_cast<int64_t>(duration * 1000.0);
  if (position > 0)
    st.position_ms = static_cast<int64_t>(position * 1000.0);
  st.valid = true;
  out.found = true;
  out.state = std::move(st);
  return out;
}

struct Adapter {
  AdapterKind kind;
  std::string name;
  std::string url;
  int64_t last_probe_ms{-1};
  AdapterResult last;
};

std::string env(const char *name)
{
#if defined(_MSC_VER)
  char *value = nullptr;
  if (_dupenv_s(&value, nullptr, name) != 0 || !value)
    return {};
  std::string result{value};
  std::free(value);
  return result;
#else
  const char *value = std::getenv(name);
  return value ? std::string{value} : std::string{};
#endif
}

// Default endpoints are probed unconditionally: a closed port answers a
// connection attempt immediately, so disabled players cost one failed connect
// per probe interval. That keeps auto-detection working with zero setup.
// Environment variables exist for non-default ports and VLC passwords.
std::vector<Adapter> build_adapters()
{
  std::vector<Adapter> adapters;
  if (lower_copy(env("PRN_ADAPTERS")) == "none")
    return adapters;

  const std::string vlc_password = env("PRN_VLC_PASSWORD");
  std::string vlc_url = env("PRN_VLC_URL");
  if (vlc_url.empty()) {
    vlc_url = "http://127.0.0.1:8080/requests/status.json";
    if (!vlc_password.empty())
      vlc_url = "http://:" + vlc_password + "@127.0.0.1:8080/requests/status.json";
  }
  adapters.push_back({AdapterKind::Vlc, "VLC media player", vlc_url});

  adapters.push_back({AdapterKind::Mpc, "MPC-HC",
                      env("PRN_MPC_URL").empty() ? "http://127.0.0.1:13579/status.json"
                                                 : env("PRN_MPC_URL")});
  adapters.push_back(
      {AdapterKind::Beefweb, "foobar2000",
       env("PRN_BEEFWEB_URL").empty()
           ? "http://127.0.0.1:8880/api/player?columns=%25artist%25,%25title%25,%25album%25"
           : env("PRN_BEEFWEB_URL")});

  return adapters;
}

// ---------------------------------------------------------------------------
// Composite service
// ---------------------------------------------------------------------------
class CompositeService final : public DetectionService {
 public:
  explicit CompositeService(std::unique_ptr<DetectionService> primary)
      : primary_(std::move(primary))
  {
  }

  ~CompositeService() override { stop(); }

  bool start() override
  {
    if (running_)
      return true;
    const bool primary_ok = primary_ && primary_->start();
    adapters_ = build_adapters();
    stop_requested_.store(false);
    worker_ = std::thread([this] { adapter_loop(); });
    running_ = true;
    // Adapters keep working when the platform backend is unavailable, so the
    // composite reports success as long as its probe thread is alive.
    return primary_ok || !adapters_.empty();
  }

  void stop() override
  {
    if (!running_)
      return;
    stop_requested_.store(true);
    if (worker_.joinable())
      worker_.join();
    if (primary_)
      primary_->stop();
    running_ = false;
  }

  std::vector<NowPlayingState> poll(int64_t now_ms) override
  {
    std::vector<NowPlayingState> states;
    if (primary_) {
      auto primary_states = primary_->poll(now_ms);
      states.insert(states.end(), std::make_move_iterator(primary_states.begin()),
                    std::make_move_iterator(primary_states.end()));
    }

    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &adapter : adapters_) {
      if (!adapter.last.found)
        continue;
      NowPlayingState st = adapter.last.state;
      if (st.status == PlaybackStatus::Playing) {
        const int64_t elapsed = now_ms - st.updated_at_ms;
        if (elapsed > 0 && elapsed < 3000)
          st.position_ms += elapsed;
      }
      states.push_back(std::move(st));
    }

    // A player that publishes both a system session and a web interface must
    // not appear twice: the system session wins (it has artwork and audio).
    for (auto it = states.begin(); it != states.end();) {
      if (it->kind != SourceKind::HttpAdapter) {
        ++it;
        continue;
      }
      const std::string key =
          lower_copy(it->title) + "\x1f" + lower_copy(it->artist);
      const bool duplicate = std::any_of(
          states.begin(), states.end(), [&](const NowPlayingState &other) {
            return &other != &*it && other.kind != SourceKind::HttpAdapter &&
                   lower_copy(other.title) + "\x1f" + lower_copy(other.artist) == key;
          });
      if (duplicate)
        it = states.erase(it);
      else
        ++it;
    }
    return states;
  }

  const char *backend_name() const override
  {
    return primary_ ? primary_->backend_name() : "HTTP adapters";
  }

 private:
  std::unique_ptr<DetectionService> primary_;
  std::vector<Adapter> adapters_;
  std::thread worker_;
  std::mutex mutex_;
  std::atomic<bool> stop_requested_{false};
  bool running_{false};

  void adapter_loop()
  {
    while (!stop_requested_.load()) {
      const int64_t now = steady_ms();
      std::vector<Adapter> snapshot;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot = adapters_;
      }

      std::vector<Adapter> updated;
      updated.reserve(snapshot.size());
      for (auto &adapter : snapshot) {
        const int64_t delay = kProbeIntervalMs;
        if (adapter.last_probe_ms >= 0 && now - adapter.last_probe_ms < delay) {
          updated.push_back(adapter);
          continue;
        }
        adapter.last_probe_ms = steady_ms();
        switch (adapter.kind) {
        case AdapterKind::Vlc:
          adapter.last = probe_vlc(adapter.url, adapter.last_probe_ms);
          break;
        case AdapterKind::Mpc:
          adapter.last = probe_mpc(adapter.url, adapter.last_probe_ms);
          break;
        case AdapterKind::Beefweb:
          adapter.last = probe_beefweb(adapter.url, adapter.last_probe_ms);
          break;
        }
        updated.push_back(adapter);
      }
      {
        std::lock_guard<std::mutex> lock(mutex_);
        adapters_ = std::move(updated);
      }

      for (int i = 0; i < kProbeIntervalMs / 50 && !stop_requested_.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
};

} // namespace

std::unique_ptr<DetectionService> with_http_adapters(
    std::unique_ptr<DetectionService> primary)
{
  return std::make_unique<CompositeService>(std::move(primary));
}

} // namespace prn
