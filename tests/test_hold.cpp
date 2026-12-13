/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/overlay_hold.hpp"

#include "test_framework.hpp"

namespace {

prn::HoldContext browser_frame(int64_t now, int64_t last_playing)
{
  prn::HoldContext ctx;
  ctx.published = true;
  ctx.published_web = true;
  ctx.overlay_ready = true;
  ctx.has_title = true;
  ctx.same_settings = true;
  ctx.last_playing_ms = last_playing;
  ctx.now_ms = now;
  ctx.pause_grace_ms = 3000;
  return ctx;
}

} // namespace

PRN_TEST(hold_browser_gap_within_grace_keeps_the_frame)
{
  PRN_CHECK(prn::should_hold_frame(browser_frame(2500, 1000)));
}

PRN_TEST(hold_browser_gap_past_grace_hides)
{
  PRN_CHECK(!prn::should_hold_frame(browser_frame(4000, 1000)));
  PRN_CHECK(!prn::should_hold_frame(browser_frame(4001, 1000)));
  PRN_CHECK(prn::should_hold_frame(browser_frame(3999, 1000)));
}

PRN_TEST(hold_non_browser_session_removal_hides_at_once)
{
  auto ctx = browser_frame(1500, 1000);
  ctx.published_web = false;
  PRN_CHECK(!prn::should_hold_frame(ctx));
}

PRN_TEST(hold_still_reported_track_hides)
{
  auto ctx = browser_frame(1500, 1000);
  ctx.still_reported = true;
  PRN_CHECK(!prn::should_hold_frame(ctx));
}

PRN_TEST(hold_settings_change_hides)
{
  auto ctx = browser_frame(1500, 1000);
  ctx.same_settings = false;
  PRN_CHECK(!prn::should_hold_frame(ctx));
}

PRN_TEST(hold_requires_frame_on_screen_and_a_playing_moment)
{
  auto ctx = browser_frame(1500, 1000);
  ctx.published = false;
  PRN_CHECK(!prn::should_hold_frame(ctx));

  ctx = browser_frame(1500, 0);
  PRN_CHECK(!prn::should_hold_frame(ctx));

  ctx = browser_frame(1500, 1000);
  ctx.has_title = false;
  PRN_CHECK(!prn::should_hold_frame(ctx));

  ctx = browser_frame(1500, 1000);
  ctx.overlay_ready = false;
  PRN_CHECK(!prn::should_hold_frame(ctx));
}
