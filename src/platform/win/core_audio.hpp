/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Windows Core Audio activity layer.
 *
 * Enumerates every application audio session through IAudioSessionManager2,
 * reports the owning process id, the executable name and the current peak
 * level (IAudioMeterInformation). This is used by the selector to identify
 * which application is actually producing sound (SMTC alone cannot tell).
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace prn::coreaudio {

struct AppAudio {
  int32_t pid{0};
  std::string exe_name;    // "Spotify.exe"
  std::string display_name; // "Spotify"
  std::string aumid;        // process AppUserModelID, e.g. Firefox's opaque id
  int32_t peak{0};          // 0..100, rounded from GetPeakValue()
  bool active{false};       // session state: AudioSessionStateActive
};

// Enumerates all sessions on all render endpoints that belong to a process.
std::vector<AppAudio> snapshot();

} // namespace prn::coreaudio
