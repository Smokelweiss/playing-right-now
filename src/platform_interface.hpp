/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Platform abstraction used by the OBS source and the CLI.
 */
#pragma once

#include "core/nowplaying_state.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace prn {

class DetectionService {
 public:
  virtual ~DetectionService() = default;

  // Prepares the backend (threads, hooks, D-Bus connection, helper process).
  virtual bool start() = 0;
  virtual void stop() = 0;

  // Non-blocking: returns all candidate states visible right now.
  virtual std::vector<NowPlayingState> poll(int64_t now_ms) = 0;

  // Human readable backend name, e.g. "Windows SMTC".
  virtual const char *backend_name() const = 0;
};

// Defined per platform:
//   src/platform/win/smtc_source.cpp     (Windows)
//   src/platform/linux/mpris_source.cpp  (Linux)
//   src/platform/macos/macos_source.mm   (macOS)
std::unique_ptr<DetectionService> create_detection_service();

} // namespace prn
