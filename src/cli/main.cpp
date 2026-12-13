/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Headless verification tool: prints the detected state without OBS.
 *   playing-right-now-cli --version
 *   playing-right-now-cli --watch [--interval 500]
 *   playing-right-now-cli --once
 */
#include "core/adapters.hpp"
#include "core/extension_state.hpp"
#include "core/music_filter.hpp"
#include "core/nowplaying_state.hpp"
#include "core/selector.hpp"
#include "core/version.hpp"
#include "core/youtube_music.hpp"
#include "platform_interface.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace {

int64_t now_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void print_state(const prn::NowPlayingState &st, prn::YoutubeMusicLookup &lookup)
{
  if (!st.valid) {
    std::printf("(no active source)\n");
    return;
  }
  std::printf("[%s|%s] %s - %s", prn::kind_to_string(st.kind), prn::status_to_string(st.status),
              st.artist.c_str(), st.title.c_str());
  if (!st.album.empty())
    std::printf("  (%s)", st.album.c_str());
  std::printf("  [%lld/%lld ms]", static_cast<long long>(st.position_ms), static_cast<long long>(st.duration_ms));
  if (!st.artwork_uri.empty())
    std::printf("  [art %dx%d]", st.artwork_width, st.artwork_height);
  prn::MusicVerdict verdict = prn::classify_music(st);
  std::string lookup_note;
  if (verdict == prn::MusicVerdict::NeedsLookup) {
    const prn::LookupOutcome outcome =
        lookup.lookup_music(st.title, st.artist);
    if (outcome == prn::LookupOutcome::Music)
      verdict = prn::MusicVerdict::Music;
    else {
      verdict = prn::MusicVerdict::NotMusic;
      if (outcome == prn::LookupOutcome::Unknown)
        lookup_note = " (lookup failed: " + lookup.last_error() + ")";
    }
  }
  std::printf("  [audio %d app \"%s\" host \"%s\" type \"%s\" music %s%s]",
              static_cast<int>(st.audio_level), st.app_id.c_str(),
              st.web_host.c_str(), st.media_type.c_str(),
              verdict == prn::MusicVerdict::Music ? "yes" : "no",
              lookup_note.c_str());
  std::printf("\n");
}

} // namespace

int main(int argc, char **argv)
{
  bool watch = false;
  bool once = false;
  int interval_ms = 500;

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--version") == 0) {
      std::printf("playing-right-now %s\n", prn::version_string());
      return 0;
    } else if (std::strcmp(argv[i], "--watch") == 0) {
      watch = true;
    } else if (std::strcmp(argv[i], "--once") == 0) {
      once = true;
    } else if (std::strcmp(argv[i], "--interval") == 0 && i + 1 < argc) {
      interval_ms = std::atoi(argv[++i]);
    } else {
      std::fprintf(stderr, "usage: %s [--version] [--once] [--watch [--interval ms]]\n", argv[0]);
      return 2;
    }
  }

  std::unique_ptr<prn::DetectionService> service =
      prn::with_extension(prn::with_http_adapters(prn::create_detection_service()));
  if (!service) {
    std::fprintf(stderr, "no detection backend compiled for this platform\n");
    return 3;
  }
  if (!service->start()) {
    std::fprintf(stderr, "detection backend failed to start\n");
    return 4;
  }

  prn::Selector selector;
  prn::YoutubeMusicLookup lookup;
  do {
    const auto candidates = service->poll(now_ms());
    const auto decision = selector.update(candidates, now_ms());
    const prn::NowPlayingState *current = nullptr;
    for (const auto &c : candidates)
      if (c.valid && c.source_id == selector.current_source())
        current = &c;
    print_state(current ? *current : prn::NowPlayingState{}, lookup);
    if (decision.changed)
      std::fflush(stdout);
    if (once)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(watch ? interval_ms : 1000));
  } while (watch);

  service->stop();
  return 0;
}
