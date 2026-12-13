/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Decides whether the frame on screen survives a gap in which no candidate is
 * accepted. A browser drops its media session between two tracks and installs
 * the next one a couple of seconds later; holding the frame through that gap
 * avoids a hide/show blink. A desktop player that removes its session has
 * really stopped, and a filter/content change means the user wants the frame
 * gone, so both hide at once.
 */
#pragma once

#include <cstdint>

namespace prn {

struct HoldContext {
  bool published{false};      // a frame is on screen
  bool published_web{false};  // it came from a browser tab
  bool overlay_ready{false};  // the OBS browser source can be fed
  bool still_reported{false}; // the same track is still an accepted candidate
  bool has_title{false};      // the published frame has a title
  bool same_settings{false};  // filter and content did not change
  int64_t last_playing_ms{0};
  int64_t now_ms{0};
  int64_t pause_grace_ms{0};
};

bool should_hold_frame(const HoldContext &ctx);

} // namespace prn
