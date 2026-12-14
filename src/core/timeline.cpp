/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/timeline.hpp"

#include <algorithm>
#include <cstdlib>

namespace prn {

namespace {

// A sample younger than this is treated as a reading of the current position;
// an older one is stale and only useful as an anchor for the estimate.
constexpr int64_t kFreshSampleMs = 2500;
// Extrapolating from a timestamp older than this is not plausible.
constexpr int64_t kMaxSampleAgeMs = 6 * 60 * 60 * 1000;
// A position that moves by more than this between two samples is a seek, not
// sampling noise.
constexpr int64_t kSeekToleranceMs = 3000;

} // namespace

TimelineTracker::Result TimelineTracker::update(const std::string &key,
                                                const TimelineSample &sample, int64_t now_ms,
                                                bool playing)
{
  const auto found = entries_.find(key);
  const bool known = found != entries_.end();
  Entry &entry = entries_[key];
  if (!known)
    entry = Entry{};
  entry.last_seen_ms = now_ms;

  int64_t age = sample.age_ms;
  if (age < 0 || age > kMaxSampleAgeMs)
    age = -1;

  int64_t candidate = sample.raw_ms;
  if (age >= 0 && age <= kFreshSampleMs)
    candidate = sample.raw_ms + age;

  const int64_t running =
      known ? entry.position_ms + (entry.playing ? now_ms - entry.sampled_at_ms : 0) : -1;

  const bool raw_changed = known && entry.raw_valid && entry.last_raw_ms != sample.raw_ms;

  int64_t position = candidate;
  if (!known) {
    position = candidate;
  } else if (sample.paused && candidate > 0 && raw_changed) {
    // A pause publishes the exact stop position; a *repeated* sample from
    // before the pause is stale and must not rewind the bar.
    position = candidate;
  } else if (candidate <= 0 && running >= kSeekToleranceMs) {
    // "Position unknown" is reported as zero by some players mid-track; that
    // must not rewind the bar to the start.
    position = running;
  } else if (raw_changed && std::llabs(candidate - running) > kSeekToleranceMs) {
    position = candidate; // a real seek, forward or backward
  } else {
    // Normal playback: the free-running estimate is never allowed to fall
    // behind the player's own sample, and a late sample is absorbed forward, so
    // the bar cannot trail the audio or rewind on a coarse update.
    position = (std::max)(candidate, running);
  }

  // Some players drop the duration while a track keeps playing; keep the last
  // known value instead of hiding the bar.
  if (sample.duration_ms > 0)
    entry.duration_ms = sample.duration_ms;
  const int64_t duration = entry.duration_ms;
  if (duration > 0 && position > duration)
    position = duration;
  if (position < 0)
    position = 0;

  entry.position_ms = position;
  entry.sampled_at_ms = now_ms;
  entry.playing = playing;
  entry.last_raw_ms = sample.raw_ms;
  entry.raw_valid = true;

  return Result{position, duration > 0 ? duration : 0};
}

void TimelineTracker::expire(int64_t now_ms, int64_t retention_ms)
{
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (now_ms - it->second.last_seen_ms > retention_ms)
      it = entries_.erase(it);
    else
      ++it;
  }
}

} // namespace prn
