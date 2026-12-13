/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Selector: picks the most likely "active" source among all candidates.
 * Pure logic, no platform dependencies -> unit testable.
 *
 * Scoring (see docs/ARCHITECTURE.md):
 *   Playing                 +3
 *   Paused                  +1
 *   Audio level > threshold +3
 *   Fresh metadata          +1
 *   User priority           -inf / +inf (ignore / pin)
 * Switch only when the challenger leads by >= 2 for >= switch_hold_ms.
 * Pause keeps the current source for pause_grace_ms (long enough to survive a
 * same-tab track switch), stop clears after stop_grace_ms.
 */
#pragma once

#include "core/nowplaying_state.hpp"

#include <map>
#include <string>
#include <vector>

namespace prn {

struct SelectorConfig {
  int32_t audio_threshold = 8;
  int32_t fresh_metadata_ms = 15000;
  int32_t switch_hold_ms = 1500;
  int32_t pause_grace_ms = 3000;
  int32_t stop_grace_ms = 800;
  int32_t lead_margin = 2;
};

struct SelectorDecision {
  bool changed{false};
  bool cleared{false};
  std::string source_id;
};

class Selector {
 public:
  explicit Selector(SelectorConfig config = {});

  // `now_ms` is a monotonic clock supplied by the caller (testable).
  SelectorDecision update(const std::vector<NowPlayingState> &candidates, int64_t now_ms);

  // Pin wins over scoring; empty string unpins. "!id" ignores the source.
  void set_pin(const std::string &pin);
  void set_ignore(const std::string &ignore);
  // Forget the current source and any pending challenger. Used when the user
  // changes a filter that may have allowed the visible source.
  void clear();
  const std::string &current_source() const { return current_; }
  const SelectorConfig &config() const { return config_; }

 private:
  int score(const NowPlayingState &st, int64_t now_ms) const;
  bool pinned_or_ignored(const NowPlayingState &st) const;

  SelectorConfig config_;
  std::string pin_;
  std::string ignore_;
  std::string current_;
  int64_t current_last_active_ms_{0};
  std::string leader_;
  int64_t leader_since_ms_{0};
};

} // namespace prn
