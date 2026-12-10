/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/selector.hpp"

#include <algorithm>

namespace prn {

Selector::Selector(SelectorConfig config) : config_(config) {}

void Selector::set_pin(const std::string &pin) { pin_ = pin; }
void Selector::set_ignore(const std::string &ignore) { ignore_ = ignore; }

int Selector::score(const NowPlayingState &st, int64_t now_ms) const
{
  if (!st.valid || !st.has_media())
    return 0;

  int score = 0;
  switch (st.status) {
  case PlaybackStatus::Playing:
    score += 3;
    break;
  case PlaybackStatus::Paused:
    score += 1;
    break;
  default:
    break;
  }

  // Audio level is graded, not binary: when two sources play at once the one
  // that is actually audible must be able to outscore the other by at least
  // `lead_margin`, otherwise hysteresis would freeze on the first source.
  if (st.audio_level > config_.audio_threshold)
    score += std::min(8, st.audio_level / 12);

  if (st.updated_at_ms > 0 && now_ms - st.updated_at_ms <= config_.fresh_metadata_ms)
    score += 1;

  return score;
}

bool Selector::pinned_or_ignored(const NowPlayingState &st) const
{
  return st.source_id == pin_ || st.source_id == ignore_ || st.app_id == ignore_;
}

SelectorDecision Selector::update(const std::vector<NowPlayingState> &candidates, int64_t now_ms)
{
  SelectorDecision decision;

  // 1) Explicit pin always wins when present and not ignored.
  if (!pin_.empty()) {
    for (const auto &st : candidates) {
      if (!st.valid)
        continue;
      if (st.source_id == pin_ || st.app_id == pin_) {
        if (st.source_id != current_) {
          current_ = st.source_id;
          decision.changed = true;
          decision.source_id = current_;
        }
        current_last_active_ms_ = now_ms;
        return decision;
      }
    }
  }

  // 2) Score every candidate that is not ignored.
  const NowPlayingState *best = nullptr;
  int best_score = 0;
  for (const auto &st : candidates) {
    if (!st.valid || !st.has_media())
      continue;
    if (pinned_or_ignored(st))
      continue;
    const int s = score(st, now_ms);
    if (s <= 0)
      continue;
    if (s > best_score) {
      best_score = s;
      best = &st;
    }
  }

  // 3) Nothing playable at all.
  if (!best) {
    if (!current_.empty() && now_ms - current_last_active_ms_ >= config_.stop_grace_ms) {
      current_.clear();
      leader_.clear();
      decision.changed = true;
      decision.cleared = true;
    }
    return decision;
  }

  // 4) Cold start: the first playable candidate is adopted immediately. The
  // hysteresis below exists to avoid flapping between sources that are already
  // known; it must not delay the very first overlay update.
  if (current_.empty()) {
    current_ = best->source_id;
    current_last_active_ms_ = now_ms;
    leader_.clear();
    decision.changed = true;
    decision.source_id = current_;
    return decision;
  }

  // 5) Grace period: keep the current source while it is merely paused.
  const NowPlayingState *current = nullptr;
  for (const auto &st : candidates)
    if (st.valid && st.source_id == current_)
      current = &st;

  if (current && current->status == PlaybackStatus::Playing)
    current_last_active_ms_ = now_ms;

  if (current && current->status == PlaybackStatus::Paused &&
      now_ms - current_last_active_ms_ < config_.pause_grace_ms) {
    return decision;
  }

  // 6) Hysteresis: challenger must lead for switch_hold_ms.
  if (best->source_id == current_) {
    current_last_active_ms_ = now_ms;
    leader_.clear();
    return decision;
  }

  const int current_score = current ? score(*current, now_ms) : 0;
  if (best_score < current_score + config_.lead_margin) {
    leader_.clear();
    return decision;
  }

  if (leader_ != best->source_id) {
    leader_ = best->source_id;
    leader_since_ms_ = now_ms;
    return decision;
  }

  if (now_ms - leader_since_ms_ >= config_.switch_hold_ms) {
    current_ = best->source_id;
    current_last_active_ms_ = now_ms;
    leader_.clear();
    decision.changed = true;
    decision.source_id = current_;
  }

  return decision;
}

} // namespace prn
