/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Position model: a stale player sample must never freeze or rewind the bar, a
 * real seek must be followed, and a dropped duration must not hide the bar.
 */
#include "core/timeline.hpp"

#include "test_framework.hpp"

using prn::TimelineSample;
using prn::TimelineTracker;

namespace {

TimelineSample sample(int64_t raw, int64_t duration = 200000, int64_t age = -1, bool paused = false)
{
  TimelineSample s;
  s.raw_ms = raw;
  s.duration_ms = duration;
  s.age_ms = age;
  s.paused = paused;
  return s;
}

} // namespace

PRN_TEST(timeline_frozen_sample_keeps_running)
{
  // A browser publishes its position once, at the start; every later poll sees
  // the same number. The estimate must keep moving at 1x instead of freezing.
  TimelineTracker t;
  const auto first = t.update("a", sample(10000), 1000, true);
  PRN_CHECK(first.position_ms == 10000);

  const auto second = t.update("a", sample(10000), 1500, true);
  PRN_CHECK(second.position_ms == 10500);

  const auto third = t.update("a", sample(10000), 3000, true);
  PRN_CHECK(third.position_ms == 12000);
}

PRN_TEST(timeline_stale_sample_never_rewinds)
{
  // Reading the same sample again after a pause used to step the bar back to
  // the old player value; the estimate must stay where it was.
  TimelineTracker t;
  t.update("a", sample(10000), 1000, true);
  const auto paused = t.update("a", sample(10000, 200000, -1, true), 9000, false);
  PRN_CHECK(paused.position_ms == 18000);
  const auto resumed = t.update("a", sample(10000), 12000, true);
  PRN_CHECK(resumed.position_ms == 18000);
}

PRN_TEST(timeline_advancing_player_is_not_delayed)
{
  // Spotify rewrites its position about once a second; a sample that is within
  // the seek tolerance of the estimate is absorbed without stepping back.
  TimelineTracker t;
  t.update("a", sample(100000), 0, true);
  const auto next = t.update("a", sample(101000), 1000, true);
  PRN_CHECK(next.position_ms == 101000);
  const auto late = t.update("a", sample(101000), 1200, true);
  PRN_CHECK(late.position_ms == 101200);
}

PRN_TEST(timeline_seek_is_followed)
{
  TimelineTracker t;
  t.update("a", sample(10000), 0, true);
  const auto jumped = t.update("a", sample(120000), 1000, true);
  PRN_CHECK(jumped.position_ms == 120000);
  const auto back = t.update("a", sample(50000), 2000, true);
  PRN_CHECK(back.position_ms == 50000);
}

PRN_TEST(timeline_zero_position_does_not_restart)
{
  // Some players report 0/0 between tracks or while an ad plays.
  TimelineTracker t;
  t.update("a", sample(50000), 0, true);
  const auto zero = t.update("a", sample(0, 0), 1000, true);
  PRN_CHECK(zero.position_ms == 51000);
  PRN_CHECK(zero.duration_ms == 200000); // last known duration is kept
}

PRN_TEST(timeline_duration_drop_keeps_bar_data)
{
  TimelineTracker t;
  t.update("a", sample(1000, 200000), 0, true);
  const auto dropped = t.update("a", sample(2000, 0), 1000, true);
  PRN_CHECK(dropped.duration_ms == 200000);
  const auto back = t.update("a", sample(3000, 200000), 2000, true);
  PRN_CHECK(back.duration_ms == 200000);
}

PRN_TEST(timeline_position_is_clamped_to_duration)
{
  TimelineTracker t;
  t.update("a", sample(199000, 200000), 0, true);
  const auto end = t.update("a", sample(199000, 200000), 5000, true);
  PRN_CHECK(end.position_ms == 200000);
}

PRN_TEST(timeline_fresh_timestamp_extends_sample)
{
  // A player that stamps its timeline ("this position was true 800 ms ago")
  // needs the sample aged forward before it is compared with the estimate.
  TimelineTracker t;
  const auto first = t.update("a", sample(60000, 200000, 800), 0, true);
  PRN_CHECK(first.position_ms == 60800);
}

PRN_TEST(timeline_paused_player_is_exact)
{
  TimelineTracker t;
  t.update("a", sample(60000), 0, true);
  // A pause two seconds later reports 62000; that is new information, so it is
  // followed even though it is behind the estimate.
  const auto paused = t.update("a", sample(62000, 200000, -1, true), 2000, false);
  PRN_CHECK(paused.position_ms == 62000);
  const auto held = t.update("a", sample(62000, 200000, -1, true), 4000, false);
  PRN_CHECK(held.position_ms == 62000);
}

PRN_TEST(timeline_paused_repeat_does_not_rewind)
{
  // The player tells us it paused but keeps repeating the position it had at
  // the previous poll; the bar must stay where the viewer saw it.
  TimelineTracker t;
  t.update("a", sample(60000), 0, true);
  const auto paused = t.update("a", sample(60000, 200000, -1, true), 3000, false);
  PRN_CHECK(paused.position_ms == 63000);
}

PRN_TEST(timeline_tracks_sessions_independently)
{
  // A browser exposes two sessions under one app id; their estimates must not
  // overwrite each other (that used to make the bar jump between tabs).
  TimelineTracker t;
  t.update("a", sample(10000), 0, true);
  t.update("b", sample(30000), 0, true);
  const auto a = t.update("a", sample(10000), 1000, true);
  const auto b = t.update("b", sample(30000), 1000, true);
  PRN_CHECK(a.position_ms == 11000);
  PRN_CHECK(b.position_ms == 31000);
}

PRN_TEST(timeline_expire_forgets_abandoned_sessions)
{
  TimelineTracker t;
  t.update("a", sample(1000), 0, true);
  t.expire(20000, 60000);
  PRN_CHECK(!t.empty());
  t.expire(70000, 60000);
  PRN_CHECK(t.empty());
}
