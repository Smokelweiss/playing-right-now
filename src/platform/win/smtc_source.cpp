/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Windows detection backend (SMTC via C++/WinRT + Core Audio activity).
 *
 * Threading model: one dedicated STA thread owns every WinRT object and runs
 * a message pump. WinRT objects are *not* passed across threads: the animating
 * STA keeps them alive. The plugin/CLI calls `poll()`, which only reads a
 * snapshot guarded by a mutex, so the OBS render/UI thread never blocks on
 * WinRT calls.
 */
#include "platform_interface.hpp"

#include "core/track_text.hpp"
#include "platform/win/core_audio.hpp"

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#include <Windows.h>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
namespace wmc = winrt::Windows::Media::Control;

namespace prn {

namespace {

constexpr UINT kRefreshIntervalMs = 500;

// Opt-in stderr tracing for diagnosing the WinRT/Core Audio pipeline outside
// OBS. `set PRN_TRACE=1 && playing-right-now-cli --once` prints stage timings.
void trace(const char *stage)
{
  if (!std::getenv("PRN_TRACE"))
    return;
  std::fprintf(stderr, "[trace] %s\n", stage);
  std::fflush(stderr);
}

int64_t steady_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// SMTC artwork is fetched asynchronously; when no bitmap is known yet the
// overlay gets an empty artwork string instead of a broken data URI.
std::string to_lower_ascii(std::string value)
{
  for (char &c : value)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return value;
}

// SMTC surfaces the same track with and without a trailing space depending on
// who refreshed the media properties. That difference used to create a second
// candidate, re-trigger the overlay entry animation and skip the lookup cache.
std::string trim_ascii(std::string text)
{
  std::size_t begin = 0;
  while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])))
    ++begin;
  std::size_t end = text.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
    --end;
  return text.substr(begin, end - begin);
}

PlaybackStatus map_status(wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus status)
{
  switch (status) {
  case wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing:
    return PlaybackStatus::Playing;
  case wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Paused:
    return PlaybackStatus::Paused;
  case wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Stopped:
  case wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Closed:
    return PlaybackStatus::Stopped;
  default:
    return PlaybackStatus::Unknown;
  }
}

// SMTC exposes an app AUMID ("Spotify.exe", "MicrosoftZuneMusic.exe", or an
// opaque hash for Firefox/LibreWolf). Core Audio exposes the executable name
// and, since the process owner is known, its AppUserModelID. The id is the
// precise link; the executable name remains a fallback for apps whose process
// has no AUMID and whose SMTC id is the image name.
bool matches_app(const std::string &app_id, const coreaudio::AppAudio &audio)
{
  if (audio.pid <= 0)
    return false;
  const std::string wanted = to_lower_ascii(app_id);
  if (wanted.empty())
    return false;
  if (!audio.aumid.empty()) {
    const std::string id = to_lower_ascii(audio.aumid);
    if (id == wanted || wanted.find(id) != std::string::npos ||
        id.find(wanted) != std::string::npos)
      return true;
  }
  if (audio.exe_name.empty())
    return false;
  const std::string exe = to_lower_ascii(audio.exe_name);
  return wanted.find(exe) != std::string::npos || exe.find(wanted) != std::string::npos;
}

} // namespace

class SmtcService final : public DetectionService {
 public:
  SmtcService() = default;
  ~SmtcService() override { stop(); }

  bool start() override
  {
    if (running_)
      return ready_.load();
    running_ = true;
    worker_ = std::thread([this] { run(); });

    // RequestAsync() is quick when the session manager is available; a short
    // bounded wait keeps start() honest without blocking OBS for long.
    const auto deadline = steady_ms() + 4000;
    while (steady_ms() < deadline) {
      if (ready_.load())
        return true;
      if (failed_.load())
        return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    return ready_.load();
  }

  void stop() override
  {
    if (!running_)
      return;
    stop_requested_.store(true);
    if (worker_.joinable())
      worker_.join();
    running_ = false;
    ready_ = false;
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

  const char *backend_name() const override { return "Windows SMTC"; }

 private:
  // ---------------------------------------------------------------------
  // Worker thread: MTA + blocking waits. SMTC and Storage.Streams are agile,
  // so no apartment marshalling is required. Blocking .get() is only safe on
  // an MTA thread; on an STA it deadlocks the async thumbnail read.
  // ---------------------------------------------------------------------
  void run()
  {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    trace("manager request begin");
    try {
      manager_ = wmc::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
      trace("manager request done");
      if (!manager_) {
        failed_.store(true);
        return;
      }
    } catch (...) {
      failed_.store(true);
      return;
    }

    // Publish the first snapshot before declaring readiness so that a caller
    // polling immediately after start() does not see an empty result.
    refresh();
    trace("first refresh done");
    ready_.store(true);

    while (!stop_requested_.load()) {
      // Sleep in small slices so stop() stays responsive.
      for (int slept = 0; slept < kRefreshIntervalMs && !stop_requested_.load(); slept += 20)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      if (stop_requested_.load())
        break;
      refresh();
    }

    manager_ = nullptr;
    winrt::uninit_apartment();
  }

  // ---------------------------------------------------------------------
  // Snapshot refresh: sessions -> media properties -> playback -> timeline.
  // ---------------------------------------------------------------------
  void refresh()
  {
    std::vector<NowPlayingState> out;
    try {
      trace("get sessions begin");
      const auto sessions = manager_.GetSessions();
      trace("get sessions done");
      for (const auto &session : sessions) {
        NowPlayingState st;
        const auto aumid = session.SourceAppUserModelId();
        st.valid = true;
        st.kind = SourceKind::Smtc;
        st.app_id = winrt::to_string(aumid);
        st.source_id = "smtc:" + st.app_id;
        st.app_name = st.app_id;
        trace(st.app_id.c_str());

        try {
          trace("media props begin");
          const auto media = session.TryGetMediaPropertiesAsync().get();
          trace("media props done");
          if (media) {
            st.artist = trim_ascii(winrt::to_string(media.Artist()));
            st.title = strip_artist_prefix(trim_ascii(winrt::to_string(media.Title())), st.artist);
            st.album = trim_ascii(winrt::to_string(media.AlbumTitle()));
            st.album_artist = trim_ascii(winrt::to_string(media.AlbumArtist()));
            st.track_number = media.TrackNumber();
            st.track_count = 0;

            const auto genres = media.Genres();
            std::string genres_csv;
            for (const auto &g : genres) {
              if (!genres_csv.empty())
                genres_csv += ",";
              genres_csv += winrt::to_string(g);
            }
            st.genre = genres_csv;

            if (const auto type = media.PlaybackType()) {
              switch (type.Value()) {
              case winrt::Windows::Media::MediaPlaybackType::Music:
                st.media_type = "music";
                break;
              case winrt::Windows::Media::MediaPlaybackType::Video:
                st.media_type = "video";
                break;
              case winrt::Windows::Media::MediaPlaybackType::Image:
                st.media_type = "image";
                break;
              default:
                break;
              }
            }

            if (media.Thumbnail()) {
              const auto stream = media.Thumbnail().OpenReadAsync().get();
              if (stream) {
                const auto stream_size = stream.Size();
                if (stream_size > 0 && stream_size <= 2 * 1024 * 1024) {
                  // DataReader wraps the stream in an IBuffer that exposes a
                  // byte accessor, so no manual ReadAsync(IBuffer, count,
                  // options) fill is needed.
                  winrt::Windows::Storage::Streams::DataReader reader(stream);
                  const auto buffer =
                      reader.ReadBuffer(static_cast<uint32_t>(stream_size));
                  if (buffer && buffer.Length() > 0) {
                    const auto access = buffer.as<winrt::impl::IBufferByteAccess>();
                    uint8_t *data = nullptr;
                    if (SUCCEEDED(access->Buffer(&data)) && data) {
                      st.artwork_uri = data_uri(winrt::to_string(stream.ContentType()), data,
                                                static_cast<size_t>(buffer.Length()));
                    }
                  }
                }
              }
            }
          }
        } catch (...) {
          // Metadata is best effort: a broken thumbnail must not kill the session.
        }

        try {
          const auto info = session.GetPlaybackInfo();
          st.status = map_status(info.PlaybackStatus());
          st.rate = 1.0;
        } catch (...) {
          st.status = PlaybackStatus::Unknown;
        }

        try {
          const auto timeline = session.GetTimelineProperties();
          const auto pos = timeline.Position();
          const auto end = timeline.EndTime();
          st.position_ms = to_ms(pos);
          const auto start = timeline.StartTime();
          st.duration_ms = to_ms(end) - to_ms(start);
          if (st.duration_ms < 0)
            st.duration_ms = 0;
          const auto last = timeline.LastUpdatedTime();
          st.can_seek = to_ms(last.time_since_epoch()) > 0;
        } catch (...) {
          st.position_ms = 0;
          st.duration_ms = 0;
        }

        // Pre-scan once per session kind to keep the loop cheap; the audio
        // library is queried once and matched in memory.
        out.push_back(st);
      }

      trace("audio snapshot begin");
      const auto audio = coreaudio::snapshot();
      trace("audio snapshot done");
      if (std::getenv("PRN_TRACE")) {
        for (const auto &app : audio)
          std::fprintf(stderr, "[trace] audio pid=%d exe='%s' aumid='%s' peak=%d active=%d\n",
                       app.pid, app.exe_name.c_str(), app.aumid.c_str(), app.peak,
                       app.active ? 1 : 0);
        std::fflush(stderr);
      }
      for (auto &st : out) {
        // Several processes can share one AUMID (two browser profiles), so the
        // app's audio level is the loudest matching process, not the first one
        // in enumeration order (that may be the silent profile).
        const coreaudio::AppAudio *loudest = nullptr;
        for (const auto &app : audio)
          if (matches_app(st.app_id, app) && (!loudest || app.peak > loudest->peak))
            loudest = &app;
        if (loudest) {
          st.pid = loudest->pid;
          st.audio_level = loudest->peak;
        }
        if (std::getenv("PRN_TRACE"))
          std::fprintf(stderr, "[trace] match app='%s' pid=%d audio=%d\n", st.app_id.c_str(),
                       st.pid, st.audio_level);
        if (st.title.empty())
          st.valid = false; // a session without media is not a candidate
        if (st.valid)
          st.confidence = st.audio_level > 8 ? 0.9 : (st.status == PlaybackStatus::Playing ? 0.7 : 0.5);
      }

    } catch (...) {
      // Manager disappeared (Shell restarted): mark the list empty.
    }

    std::lock_guard<std::mutex> lock(mutex_);
    states_ = std::move(out);
    sampled_at_ = steady_ms();
  }

  static int64_t to_ms(const winrt::Windows::Foundation::TimeSpan &span)
  {
    return span.count() / 10000; // 100 ns ticks -> ms
  }

  static std::string data_uri(const std::string &content_type, const uint8_t *data, size_t size)
  {
    if (!data || size == 0 || content_type.empty())
      return {};
    std::string mime = content_type;
    // Strip ";charset" and keep the first part only.
    const auto semi = mime.find(';');
    if (semi != std::string::npos)
      mime.resize(semi);
    if (mime.empty() || mime.find("image/") != 0)
      mime = "image/png";

    std::string out;
    out.reserve(size + size / 2 + 32);
    out += "data:";
    out += mime;
    out += ";base64,";
    base64_encode(data, size, out);
    return out;
  }

  static void base64_encode(const uint8_t *data, size_t size, std::string &out)
  {
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0;
    out.reserve(out.size() + (size / 3 + 1) * 4);
    for (; i + 2 < size; i += 3) {
      const uint32_t v = (uint32_t)data[i] << 16 | (uint32_t)data[i + 1] << 8 | data[i + 2];
      out += table[(v >> 18) & 0x3F];
      out += table[(v >> 12) & 0x3F];
      out += table[(v >> 6) & 0x3F];
      out += table[v & 0x3F];
    }
    if (i < size) {
      const int rest = static_cast<int>(size - i);
      const uint32_t v = (uint32_t)data[i] << 16 |
                         (rest == 2 ? (uint32_t)data[i + 1] << 8 : 0);
      out += table[(v >> 18) & 0x3F];
      out += table[(v >> 12) & 0x3F];
      out += rest == 2 ? table[(v >> 6) & 0x3F] : '=';
      out += '=';
    }
  }

  bool running_{false};
  std::atomic<bool> ready_{false};
  std::atomic<bool> failed_{false};
  std::atomic<bool> stop_requested_{false};
  std::thread worker_;
  std::mutex mutex_;
  std::vector<NowPlayingState> states_;
  int64_t sampled_at_{0};
  wmc::GlobalSystemMediaTransportControlsSessionManager manager_{nullptr};
};

std::unique_ptr<DetectionService> create_detection_service()
{
  return std::make_unique<SmtcService>();
}

} // namespace prn
