/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Windows detection backend (SMTC via C++/WinRT + Core Audio activity).
 *
 * Threading model: one dedicated MTA thread owns every WinRT object and runs
 * the blocking async waits. WinRT objects are *not* shared across threads: the
 * plugin/CLI calls `poll()`, which only reads a snapshot guarded by a mutex, so
 * the OBS render/UI thread never blocks on WinRT calls.
 */
#include "platform_interface.hpp"

#include "core/timeline.hpp"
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
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
namespace wmc = winrt::Windows::Media::Control;

namespace prn {

namespace {

constexpr UINT kRefreshIntervalMs = 500;

// A session can disappear from GetSessions() for a poll or two (a page reload,
// a metadata rewrite). Its cover and position estimate must survive that long
// or every hiccup would restart the progress bar from the stale player value.
constexpr int64_t kCacheRetentionMs = 10 * 60 * 1000;

// SMTC thumbnails are album covers of a few dozen kilobytes; anything beyond
// this cap is not worth base64-inflating into the overlay JSON.
constexpr std::uint64_t kMaxArtworkBytes = 2 * 1024 * 1024;
// A player can publish its bitmap a moment after the metadata; a track whose
// first read found no thumbnail is re-checked this often.
constexpr int64_t kArtworkRetryMs = 4000;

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

// 0 = not this app, 1 = fuzzy (substring) match, 2 = exact executable name,
// 3 = exact AppUserModelID. A higher score wins when several processes share the
// same id, so a louder unrelated process that merely contains the SMTC id as a
// substring cannot lend its peak to the candidate.
int app_match_score(const std::string &app_id, const coreaudio::AppAudio &audio)
{
  if (audio.pid <= 0)
    return 0;
  const std::string wanted = to_lower_ascii(app_id);
  if (wanted.empty())
    return 0;
  int score = 0;
  if (!audio.aumid.empty()) {
    const std::string id = to_lower_ascii(audio.aumid);
    if (id == wanted)
      return 3;
    if (wanted.find(id) != std::string::npos || id.find(wanted) != std::string::npos)
      score = 1;
  }
  if (audio.exe_name.empty())
    return score;
  const std::string exe = to_lower_ascii(audio.exe_name);
  const std::string stem = exe.size() > 4 && exe.compare(exe.size() - 4, 4, ".exe") == 0
                               ? exe.substr(0, exe.size() - 4)
                               : exe;
  if (stem == wanted || exe == wanted)
    return 2;
  if (wanted.find(exe) != std::string::npos || exe.find(wanted) != std::string::npos)
    return score > 0 ? score : 1;
  return score;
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
        // A refresh normally happens every 500 ms; a longer gap (a busy audio
        // snapshot, a slow WinRT call) must not freeze the progress bar, so the
        // estimate keeps running and is only bounded by the track duration.
        if (elapsed > 0 && elapsed < 10000)
          st.position_ms += elapsed;
        if (st.duration_ms > 0 && st.position_ms > st.duration_ms)
          st.position_ms = st.duration_ms;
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
    // Sessions are identified by app id alone, and one app (a browser) can own
    // several media sessions at once (two tabs, a podcast and a music tab).
    // Caches must therefore be keyed by app *and* track, otherwise every
    // refresh evicts the other tab's entry.
    std::set<std::string> seen_artwork_keys;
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

            // Thumbnails cost a stream read plus base64 encoding, so they are
            // cached per session and re-read only when the track changes. A
            // player that publishes no bitmap is re-checked after a short
            // delay instead of on every 500 ms refresh.
            const std::string art_key =
                st.title + '\x1f' + st.artist + '\x1f' + st.album;
            const std::string cache_key = st.source_id + '\x1f' + art_key;
            ArtworkCache &cached = artwork_cache_[cache_key];
            const int64_t now = steady_ms();
            if (cached.key == art_key &&
                (!cached.uri.empty() || now < cached.retry_after_ms)) {
              st.artwork_uri = cached.uri;
            } else {
              st.artwork_uri = fetch_artwork(media);
              cached.key = art_key;
              cached.uri = st.artwork_uri;
              cached.retry_after_ms = st.artwork_uri.empty() ? now + kArtworkRetryMs : 0;
            }
            seen_artwork_keys.insert(cache_key);
            cached.last_seen_ms = now;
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
          const int64_t raw_ms = to_ms(timeline.Position());
          int64_t reported_duration = to_ms(timeline.EndTime()) - to_ms(timeline.StartTime());
          if (reported_duration < 0)
            reported_duration = 0;
          const int64_t updated_wall_ms =
              filetime_to_unix_ms(to_ms(timeline.LastUpdatedTime().time_since_epoch()));
          st.can_seek = updated_wall_ms > 0;

          // Players publish their timeline in coarse steps; see
          // core/timeline.hpp for how the position is kept running between
          // samples. The key keeps one estimate per session *and* track, so a
          // browser with two tabs playing never mixes their positions.
          const int64_t now = steady_ms();
          const std::string anchor_key =
              st.source_id + '\x1f' + st.title + '\x1f' + st.artist;

          // Age of the reported position: the moment it was last true. A player
          // that never refreshes its timeline keeps the play/seek timestamp.
          int64_t sample_age_ms = -1;
          if (updated_wall_ms > 0)
            sample_age_ms = wall_ms() - updated_wall_ms;

          TimelineSample sample;
          sample.raw_ms = raw_ms;
          sample.duration_ms = reported_duration;
          sample.age_ms = sample_age_ms;
          sample.paused = st.status == PlaybackStatus::Paused;
          const auto resolved =
              timeline_.update(anchor_key, sample, now, st.status == PlaybackStatus::Playing);
          st.position_ms = resolved.position_ms;
          st.duration_ms = resolved.duration_ms;

          if (std::getenv("PRN_TRACE"))
            std::fprintf(stderr,
                         "[trace] timeline %s raw=%lld dur=%lld age=%lld pos=%lld status=%s\n",
                         st.app_id.c_str(), static_cast<long long>(raw_ms),
                         static_cast<long long>(reported_duration),
                         static_cast<long long>(sample_age_ms),
                         static_cast<long long>(resolved.position_ms),
                         status_to_string(st.status));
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
      for (auto &st : out) {
        // Several processes can share one AUMID (two browser profiles), so the
        // app's audio level is the loudest matching process, not the first one
        // in enumeration order (that may be the silent profile).
        const coreaudio::AppAudio *loudest = nullptr;
        int best_score = 0;
        for (const auto &app : audio) {
          const int score = app_match_score(st.app_id, app);
          if (score == 0)
            continue;
          if (!loudest || score > best_score || (score == best_score && app.peak > loudest->peak)) {
            loudest = &app;
            best_score = score;
          }
        }
        if (loudest) {
          st.pid = loudest->pid;
          st.audio_level = loudest->peak;
        }
        if (st.title.empty())
          st.valid = false; // a session without media is not a candidate
        if (st.valid)
          st.confidence = st.audio_level > 8 ? 0.9 : (st.status == PlaybackStatus::Playing ? 0.7 : 0.5);
      }

      // Cached covers of sessions that went away (or skipped to another track)
      // must not linger, but a session that is only missing for a poll or two
      // keeps its entry.
      const int64_t stale_before = steady_ms() - kCacheRetentionMs;
      for (auto it = artwork_cache_.begin(); it != artwork_cache_.end();) {
        if (seen_artwork_keys.count(it->first) == 0 && it->second.last_seen_ms < stale_before)
          it = artwork_cache_.erase(it);
        else
          ++it;
      }
      timeline_.expire(steady_ms(), kCacheRetentionMs);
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

  static int64_t wall_ms()
  {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
  }

  // Timeline timestamps are 100 ns ticks counted from 1601-01-01.
  static int64_t filetime_to_unix_ms(int64_t ticks)
  {
    if (ticks <= 0)
      return 0;
    return ticks / 10000 - 11644473600000LL;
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

  // Reads the session bitmap and turns it into a data URI, or an empty string
  // when the player publishes no thumbnail (or one that cannot be read). Best
  // effort: a broken bitmap must never kill the session.
  static std::string fetch_artwork(
      const wmc::GlobalSystemMediaTransportControlsSessionMediaProperties &media)
  {
    if (!media)
      return {};
    const auto thumbnail = media.Thumbnail();
    if (!thumbnail)
      return {};
    try {
      const auto stream = thumbnail.OpenReadAsync().get();
      const auto stream_size = stream ? stream.Size() : 0;
      if (stream_size == 0 || stream_size > kMaxArtworkBytes)
        return {};
      // DataReader reads from an internal buffer; reading it before it has
      // been filled throws E_BOUNDS (0x8000000B), which is why covers stayed
      // empty. Fill it explicitly, then read.
      winrt::Windows::Storage::Streams::DataReader reader(stream);
      reader.InputStreamOptions(winrt::Windows::Storage::Streams::InputStreamOptions::None);
      uint64_t loaded = 0;
      while (loaded < stream_size) {
        const uint32_t chunk =
            reader.LoadAsync(static_cast<uint32_t>(stream_size - loaded)).get();
        if (chunk == 0)
          break;
        loaded += chunk;
      }
      if (loaded == 0)
        return {};
      const auto buffer = reader.ReadBuffer(static_cast<uint32_t>(loaded));
      if (!buffer || buffer.Length() == 0)
        return {};
      const auto access = buffer.as<winrt::impl::IBufferByteAccess>();
      uint8_t *data = nullptr;
      if (FAILED(access->Buffer(&data)) || !data)
        return {};
      return data_uri(winrt::to_string(stream.ContentType()), data, buffer.Length());
    } catch (const winrt::hresult_error &error) {
      char note[48];
      std::snprintf(note, sizeof note, "artwork failed code=0x%08x",
                    static_cast<unsigned>(error.code()));
      trace(note);
      return {};
    }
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

  // One cached bitmap per app id; touched only on the worker thread.
  struct ArtworkCache {
    std::string key; // track the cached bitmap belongs to
    std::string uri; // empty when the player published no bitmap
    int64_t retry_after_ms{0};
    int64_t last_seen_ms{0};
  };
  std::map<std::string, ArtworkCache> artwork_cache_;

  // Free-running playback position per session and track; touched only on the
  // worker thread. See core/timeline.hpp.
  TimelineTracker timeline_;
};

std::unique_ptr<DetectionService> create_detection_service()
{
  return std::make_unique<SmtcService>();
}

} // namespace prn
