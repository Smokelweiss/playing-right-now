/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/nowplaying_state.hpp"

namespace prn {

const char *status_to_string(PlaybackStatus status)
{
  switch (status) {
  case PlaybackStatus::Playing:
    return "playing";
  case PlaybackStatus::Paused:
    return "paused";
  case PlaybackStatus::Stopped:
    return "stopped";
  case PlaybackStatus::Unknown:
  default:
    return "none";
  }
}

PlaybackStatus status_from_string(const std::string &value)
{
  if (value == "playing")
    return PlaybackStatus::Playing;
  if (value == "paused")
    return PlaybackStatus::Paused;
  if (value == "stopped")
    return PlaybackStatus::Stopped;
  return PlaybackStatus::Unknown;
}

const char *kind_to_string(SourceKind kind)
{
  switch (kind) {
  case SourceKind::Smtc:
    return "smtc";
  case SourceKind::Mpris:
    return "mpris";
  case SourceKind::AppleMediaRemote:
    return "mediaremote";
  case SourceKind::HttpAdapter:
    return "adapter";
  case SourceKind::Extension:
    return "extension";
  }
  return "unknown";
}

} // namespace prn
