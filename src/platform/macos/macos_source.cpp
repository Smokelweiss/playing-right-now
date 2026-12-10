/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * macOS detection backend (preview).
 *
 * macOS has no public now-playing API. The supported route uses the
 * MediaRemoteAdapter helper (BSD-3-Clause, https://github.com/ungive/
 * mediaremote-adapter): a Perl script that loads a helper framework and
 * streams JSON on stdout from a system binary entitled to MediaRemote.
 *
 * The adapter is *not* linked into the plugin. It is bundled under
 * `data/macos/` by the packaging step and started as a child process here.
 * When it is not bundled, a conservative AppleScript fallback covers the two
 * players that expose scriptable state (Spotify and Apple Music).
 *
 * This backend never runs on the OBS render thread: the child process and the
 * JSON parsing live on a dedicated worker thread.
 */
#include "platform_interface.hpp"

#include "core/json_lite.hpp"

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern char **environ;

namespace prn {

namespace {

constexpr const char *kPerl = "/usr/bin/perl";
constexpr const char *kAppleScript = "/usr/bin/osascript";
constexpr int64_t kAppleScriptPollMs = 1000;

int64_t steady_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string dirname_of(const std::string &path)
{
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? std::string{} : path.substr(0, slash);
}

std::string this_binary_dir()
{
  Dl_info info{};
  if (!dladdr(reinterpret_cast<void *>(&this_binary_dir), &info) || !info.dli_fname)
    return {};
  return dirname_of(info.dli_fname);
}

// The macOS bundle installs data to <bundle>/Contents/Resources/data/, the
// binary itself lives in <bundle>/Contents/MacOS/. The CLI is a plain binary
// and relies on the environment variables instead.
std::string resource_path(const std::string &relative)
{
  if (const char *env = std::getenv("PRN_RESOURCE_DIR")) {
    const std::string base{env};
    return base + "/" + relative;
  }
  const std::string bin = this_binary_dir();
  if (bin.empty())
    return {};
  return bin + "/../Resources/data/" + relative;
}

std::string env_or_resource(const char *env_name, const std::string &relative)
{
  if (const char *env = std::getenv(env_name); env && *env)
    return env;
  return resource_path(relative);
}

bool file_exists(const std::string &path)
{
  return !path.empty() && ::access(path.c_str(), R_OK) == 0;
}

std::vector<std::string> split_lines(std::string &buffer)
{
  std::vector<std::string> lines;
  size_t start = 0;
  while (true) {
    const size_t newline = buffer.find('\n', start);
    if (newline == std::string::npos)
      break;
    lines.push_back(buffer.substr(start, newline - start));
    start = newline + 1;
  }
  buffer.erase(0, start);
  return lines;
}

std::string build_artwork_uri(const jsonlite::Value &payload)
{
  const std::string data = payload.get_string("artworkData");
  if (data.empty() || data.size() > 2 * 1024 * 1024)
    return {};
  std::string mime = payload.get_string("artworkMimeType");
  if (mime.empty())
    mime = "image/jpeg";
  return "data:" + mime + ";base64," + data;
}

bool payload_to_state(const jsonlite::Value &payload, int64_t now_ms, NowPlayingState &st)
{
  const std::string title = payload.get_string("title");
  if (title.empty())
    return false;

  st.valid = true;
  st.kind = SourceKind::AppleMediaRemote;
  st.title = title;
  st.artist = payload.get_string("artist");
  st.album = payload.get_string("album");
  st.album_artist = payload.get_string("albumArtist");
  st.genre = payload.get_string("genre");
  st.track_number = static_cast<int32_t>(payload.get_number("trackNumber"));
  st.track_count = static_cast<int32_t>(payload.get_number("totalTrackCount"));

  const double duration_s = payload.get_number("duration");
  if (duration_s > 0)
    st.duration_ms = static_cast<int64_t>(duration_s * 1000.0);
  const double elapsed_s = payload.get_number("elapsedTime");
  if (elapsed_s > 0)
    st.position_ms = static_cast<int64_t>(elapsed_s * 1000.0);
  const double rate = payload.get_number("playbackRate");
  if (rate > 0)
    st.rate = rate;

  st.status = payload.get_bool("playing") ? PlaybackStatus::Playing : PlaybackStatus::Paused;
  st.artwork_uri = build_artwork_uri(payload);

  const std::string bundle = payload.get_string("bundleIdentifier");
  st.app_id = bundle;
  st.source_id = "mediaremote:" + bundle;
  st.app_name = bundle;

  st.updated_at_ms = now_ms;
  st.confidence = 1.0;
  return true;
}

class MacService final : public DetectionService {
 public:
  MacService() = default;
  ~MacService() override { stop(); }

  bool start() override
  {
    if (running_)
      return true;
    script_ = env_or_resource("PRN_MEDIAREMOTE_SCRIPT", "macos/mediaremote-adapter.pl");
    framework_ = env_or_resource("PRN_MEDIAREMOTE_FRAMEWORK", "macos/MediaRemoteAdapter.framework");

    if (file_exists(script_) && file_exists(framework_)) {
      if (!spawn_adapter())
        blog_fallback("adapter spawn failed");
    } else {
      blog_fallback("adapter not bundled");
    }

    running_ = true;
    worker_ = std::thread([this] {
      if (adapter_pid_ > 0)
        adapter_loop();
      else
        applescript_loop();
    });
    return true;
  }

  void stop() override
  {
    if (!running_)
      return;
    stop_requested_.store(true);
    if (adapter_pid_ > 0)
      ::kill(adapter_pid_, SIGTERM);
    if (worker_.joinable())
      worker_.join();
    if (adapter_pid_ > 0) {
      int status = 0;
      ::waitpid(adapter_pid_, &status, 0);
      adapter_pid_ = 0;
    }
    running_ = false;
  }

  std::vector<NowPlayingState> poll(int64_t now_ms) override
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto snapshot = states_;
    for (auto &st : snapshot) {
      if (st.status == PlaybackStatus::Playing) {
        const int64_t elapsed = now_ms - sampled_at_;
        if (elapsed > 0 && elapsed < 2000)
          st.position_ms += elapsed;
      }
    }
    return snapshot;
  }

  const char *backend_name() const override
  {
    return adapter_pid_ > 0 ? "macOS MediaRemote" : "macOS AppleScript";
  }

 private:
  std::mutex mutex_;
  std::vector<NowPlayingState> states_;
  std::string script_;
  std::string framework_;
  std::thread worker_;
  std::atomic<bool> stop_requested_{false};
  bool running_{false};
  int adapter_pid_{-1};
  int adapter_out_{-1};
  int64_t sampled_at_{0};
  int64_t last_applescript_at_{0};

  void blog_fallback(const char *reason)
  {
    if (std::getenv("PRN_TRACE"))
      std::fprintf(stderr, "[trace] %s; AppleScript fallback\n", reason);
  }

  bool spawn_adapter()
  {
    int out_pipe[2] = {-1, -1};
    if (::pipe(out_pipe) != 0)
      return false;

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, out_pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, out_pipe[0]);
    posix_spawn_file_actions_addclose(&actions, out_pipe[1]);

    const char *argv[] = {kPerl, script_.c_str(), framework_.c_str(), "stream", "--no-diff", nullptr};
    char *envp[] = {nullptr};

    pid_t pid = -1;
    const int rc = posix_spawn(&pid, kPerl, &actions, nullptr,
                               const_cast<char **>(argv), envp);
    posix_spawn_file_actions_destroy(&actions);

    if (rc != 0) {
      ::close(out_pipe[0]);
      ::close(out_pipe[1]);
      return false;
    }

    ::close(out_pipe[1]);
    adapter_pid_ = static_cast<int>(pid);
    adapter_out_ = out_pipe[0];
    return true;
  }

  void publish(const jsonlite::Value &payload, int64_t now_ms)
  {
    NowPlayingState st;
    std::vector<NowPlayingState> next;
    if (payload_to_state(payload, now_ms, st))
      next.push_back(std::move(st));

    std::lock_guard<std::mutex> lock(mutex_);
    states_ = std::move(next);
    sampled_at_ = now_ms;
  }

  void adapter_loop()
  {
    std::string buffer;
    char chunk[4096];

    while (!stop_requested_.load()) {
      const ssize_t n = ::read(adapter_out_, chunk, sizeof(chunk));
      if (n <= 0)
        break;
      buffer.append(chunk, static_cast<size_t>(n));

      for (auto &line : split_lines(buffer)) {
        if (line.empty())
          continue;
        jsonlite::Value root;
        const jsonlite::Value *payload = nullptr;
        if (jsonlite::parse(line, root)) {
          const jsonlite::Value *candidate = root.get("payload");
          if (candidate && candidate->is_object())
            payload = candidate;
        }
        if (!payload) {
          // `get`-shaped documents (no stream wrapper) are accepted too.
          payload = &root;
        }
        publish(*payload, steady_ms());
      }
    }

    ::close(adapter_out_);
    adapter_out_ = -1;
  }

  // AppleScript fallback. It is intentionally minimal: two scriptable players,
  // polled once per second, and only while the adapter is unavailable.
  void applescript_loop()
  {
    while (!stop_requested_.load()) {
      const int64_t now = steady_ms();
      if (now - last_applescript_at_ >= kAppleScriptPollMs) {
        last_applescript_at_ = now;
        std::vector<NowPlayingState> next;
        NowPlayingState spotify;
        if (read_spotify(now, spotify))
          next.push_back(std::move(spotify));
        NowPlayingState music;
        if (read_music(now, music))
          next.push_back(std::move(music));
        std::lock_guard<std::mutex> lock(mutex_);
        states_ = std::move(next);
        sampled_at_ = now;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
  }

  bool read_spotify(int64_t now_ms, NowPlayingState &st)
  {
    const char *script =
        "tell application \"System Events\"\n"
        " if not (exists process \"Spotify\") then return \"\"\n"
        "end tell\n"
        "tell application \"Spotify\"\n"
        " if player state is stopped then return \"\"\n"
        "set ps to \"paused\"\n"
        "if player state is playing then set ps to \"playing\"\n"
        "set d to ps & \"~|~\" & (name of current track) & \"~|~\" & "
        "(artist of current track) & \"~|~\" & (album of current track) & \"~|~\" & "
        "(duration of current track) & \"~|~\" & (player position)\n"
        "return d\n"
        "end tell";
    return run_applescript(script, "com.spotify.client", "Spotify", SourceKind::AppleMediaRemote, now_ms, st);
  }

  bool read_music(int64_t now_ms, NowPlayingState &st)
  {
    const char *script =
        "tell application \"System Events\"\n"
        " if not (exists process \"Music\") then return \"\"\n"
        "end tell\n"
        "tell application \"Music\"\n"
        " if player state is stopped then return \"\"\n"
        "set ps to \"paused\"\n"
        "if player state is playing then set ps to \"playing\"\n"
        "set d to ps & \"~|~\" & (name of current track) & \"~|~\" & "
        "(artist of current track) & \"~|~\" & (album of current track) & \"~|~\" & "
        "(duration of current track) & \"~|~\" & (player position)\n"
        "return d\n"
        "end tell";
    return run_applescript(script, "com.apple.Music", "Music", SourceKind::AppleMediaRemote, now_ms, st);
  }

  bool run_applescript(const char *script, const char *bundle_id, const char *app_name,
                       SourceKind kind, int64_t now_ms, NowPlayingState &st)
  {
    int out_pipe[2] = {-1, -1};
    if (::pipe(out_pipe) != 0)
      return false;

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, out_pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, out_pipe[0]);
    posix_spawn_file_actions_addclose(&actions, out_pipe[1]);

    const char *argv[] = {kAppleScript, "-e", script, nullptr};
    char *envp[] = {nullptr};

    pid_t pid = -1;
    const int rc = posix_spawn(&pid, kAppleScript, &actions, nullptr,
                               const_cast<char **>(argv), envp);
    posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) {
      ::close(out_pipe[0]);
      ::close(out_pipe[1]);
      return false;
    }

    ::close(out_pipe[1]);
    std::string output;
    char chunk[1024];
    ssize_t n = 0;
    while ((n = ::read(out_pipe[0], chunk, sizeof(chunk))) > 0)
      output.append(chunk, static_cast<size_t>(n));
    ::close(out_pipe[0]);

    int status = 0;
    ::waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
      return false;

    std::vector<std::string> fields;
    const std::string sep = "~|~";
    size_t start = 0;
    while (true) {
      const size_t pos = output.find(sep, start);
      if (pos == std::string::npos) {
        fields.push_back(output.substr(start));
        break;
      }
      fields.push_back(output.substr(start, pos - start));
      start = pos + sep.size();
    }
    if (fields.size() < 6)
      return false;

    for (auto &field : fields) {
      while (!field.empty() && (field.back() == '\n' || field.back() == '\r'))
        field.pop_back();
    }
    if (fields[1].empty())
      return false;

    st.valid = true;
    st.kind = kind;
    st.app_id = bundle_id;
    st.app_name = app_name;
    st.source_id = std::string("mediaremote:") + bundle_id;
    st.title = fields[1];
    st.artist = fields[2];
    st.album = fields[3];
    st.duration_ms = static_cast<int64_t>(std::atof(fields[4].c_str()) * 1000.0);
    st.position_ms = static_cast<int64_t>(std::atof(fields[5].c_str()) * 1000.0);
    st.status = fields[0].find("playing") != std::string::npos ? PlaybackStatus::Playing
                                                              : PlaybackStatus::Paused;
    st.updated_at_ms = now_ms;
    st.confidence = 0.8;
    return true;
  }
};

} // namespace

std::unique_ptr<DetectionService> create_detection_service()
{
  return std::make_unique<MacService>();
}

} // namespace prn
