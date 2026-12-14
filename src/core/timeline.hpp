/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Playback position model shared by every SMTC session.
 *
 * Players publish their timeline in coarse steps: Spotify rewrites it about
 * once a second, browsers only when playback starts, pauses or seeks. Between
 * those samples the position has to be extrapolated locally, or the overlay's
 * progress bar trails the audio, freezes, or rewinds as soon as the player
 * repeats an old sample. This file holds that logic, free of WinRT, so it can
 * be tested with a synthetic clock.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace prn {

// One timeline reading as the platform backend sees it.
struct TimelineSample {
  int64_t raw_ms = 0;      // position the player last published
  int64_t duration_ms = 0; // duration the player published, 0 = unknown
  int64_t age_ms = -1;     // age of raw_ms, -1 = the player gives no timestamp
  bool paused = false;     // a paused player reports an exact position
};

class TimelineTracker {
 public:
  struct Result {
    int64_t position_ms = 0;
    int64_t duration_ms = 0;
  };

  // `now_ms` is a monotonic clock. `playing` is whether the player is playing
  // right now; a sample is only extrapolated while it is.
  Result update(const std::string &key, const TimelineSample &sample, int64_t now_ms,
                bool playing);

  // Forget sessions that have not been updated for `retention_ms`. A session
  // can vanish from the platform for a poll or two (a page reload); keeping it
  // briefly prevents the progress bar from restarting at the stale sample.
  void expire(int64_t now_ms, int64_t retention_ms);

  bool empty() const { return entries_.empty(); }

 private:
  struct Entry {
    int64_t position_ms = 0;
    int64_t duration_ms = 0;
    int64_t sampled_at_ms = 0;
    int64_t last_seen_ms = 0;
    int64_t last_raw_ms = -1;
    bool raw_valid = false;
    bool playing = false;
  };

  std::map<std::string, Entry> entries_;
};

} // namespace prn
