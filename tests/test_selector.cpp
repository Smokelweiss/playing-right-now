/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "test_framework.hpp"

#include "core/selector.hpp"

namespace {

prn::NowPlayingState make(const char *id, prn::PlaybackStatus status, int audio = 0, int64_t updated = -1)
{
  prn::NowPlayingState st;
  st.valid = true;
  st.source_id = id;
  st.app_id = id;
  st.title = "Track";
  st.artist = "Artist";
  st.status = status;
  st.audio_level = audio;
  st.updated_at_ms = updated;
  return st;
}

} // namespace

PRN_TEST(selector_ignores_empty_candidates)
{
  prn::Selector selector;
  const auto d = selector.update({}, 0);
  PRN_CHECK(!d.changed);
  PRN_CHECK(selector.current_source().empty());
}

PRN_TEST(selector_picks_playing_source_immediately)
{
  prn::Selector selector;
  const auto d = selector.update({make("a", prn::PlaybackStatus::Playing, 40, 100)}, 100);
  PRN_CHECK(d.changed);
  PRN_CHECK(selector.current_source() == "a");
}

PRN_TEST(selector_keeps_paused_source_within_grace)
{
  // Pause grace alone must keep the source: the last playing poll was at 100,
  // so a paused report at 3099 is still 2999 ms quiet (inside 3000 ms) and
  // nothing else plays.
  prn::Selector selector;
  selector.update({make("a", prn::PlaybackStatus::Playing, 40, 100)}, 100);
  const auto d = selector.update({make("a", prn::PlaybackStatus::Paused, 0, 100)}, 3099);
  PRN_CHECK(!d.changed);
  PRN_CHECK(!d.cleared);
  PRN_CHECK(selector.current_source() == "a");

  // One poll past the grace the paused source is released.
  const auto after = selector.update({make("a", prn::PlaybackStatus::Paused, 0, 100)}, 3101);
  PRN_CHECK(after.cleared);
  PRN_CHECK(selector.current_source().empty());
}

PRN_TEST(selector_clear_drops_current_source)
{
  prn::Selector selector;
  selector.update({make("a", prn::PlaybackStatus::Playing, 40, 100)}, 100);
  PRN_CHECK(selector.current_source() == "a");
  selector.clear();
  PRN_CHECK(selector.current_source().empty());
  const auto d = selector.update({}, 500);
  PRN_CHECK(!d.changed);
}

PRN_TEST(selector_readopts_playing_source_after_clear)
{
  prn::Selector selector;
  selector.update({make("a", prn::PlaybackStatus::Playing, 40, 100)}, 100);
  selector.clear();
  const auto d = selector.update({make("a", prn::PlaybackStatus::Playing, 40, 400)}, 500);
  PRN_CHECK(d.changed && !d.cleared);
  PRN_CHECK(selector.current_source() == "a");
}

PRN_TEST(selector_clear_after_stop_grace)
{
  prn::Selector selector;
  selector.update({make("a", prn::PlaybackStatus::Playing, 40, 100)}, 100);
  auto d = selector.update({}, 100 + 799);
  PRN_CHECK(!d.cleared);
  d = selector.update({}, 100 + 801);
  PRN_CHECK(d.cleared);
  PRN_CHECK(selector.current_source().empty());
}

PRN_TEST(selector_pin_wins)
{
  prn::Selector selector;
  selector.set_pin("b");
  const auto d = selector.update({make("a", prn::PlaybackStatus::Playing, 80, 100),
                                  make("b", prn::PlaybackStatus::Paused, 0, 100)},
                                100);
  PRN_CHECK(d.changed);
  PRN_CHECK(selector.current_source() == "b");
}

PRN_TEST(selector_ignore_skips_source)
{
  prn::Selector selector;
  selector.set_ignore("a");
  const auto d = selector.update({make("a", prn::PlaybackStatus::Playing, 80, 100),
                                  make("b", prn::PlaybackStatus::Playing, 40, 100)},
                                100);
  PRN_CHECK(d.changed);
  PRN_CHECK(selector.current_source() == "b");
}

PRN_TEST(selector_hysteresis_requires_hold)
{
  prn::Selector selector;
  // "a" plays with audio; switch to "b" briefly, then back: no switch.
  selector.update({make("a", prn::PlaybackStatus::Playing, 40, 100)}, 1000);

  auto both = std::vector<prn::NowPlayingState>{make("a", prn::PlaybackStatus::Playing, 40, 1500),
                                                make("b", prn::PlaybackStatus::Playing, 70, 1500)};
  auto d = selector.update(both, 1500);
  PRN_CHECK(!d.changed); // leader clock starts, nothing switches yet

  d = selector.update(both, 1500 + 1400);
  PRN_CHECK(!d.changed); // still inside switch_hold_ms

  d = selector.update(both, 1500 + 1600);
  PRN_CHECK(d.changed);
  PRN_CHECK(selector.current_source() == "b");
}

PRN_TEST(selector_does_not_switch_without_margin)
{
  prn::Selector selector;
  selector.update({make("a", prn::PlaybackStatus::Playing, 40, 100)}, 100);
  // "b" scores equal (both playing, no audio) -> no lead margin -> stay on "a".
  auto both = std::vector<prn::NowPlayingState>{make("a", prn::PlaybackStatus::Playing, 0, 100),
                                                make("b", prn::PlaybackStatus::Playing, 0, 100)};
  for (int64_t t = 1000; t <= 5000; t += 500) {
    const auto d = selector.update(both, t);
    PRN_CHECK(!d.changed);
  }
  PRN_CHECK(selector.current_source() == "a");
}

PRN_TEST(selector_lower_score_never_switches)
{
  prn::Selector selector;
  selector.update({make("a", prn::PlaybackStatus::Playing, 80, 100)}, 100);
  auto both = std::vector<prn::NowPlayingState>{make("a", prn::PlaybackStatus::Playing, 80, 100),
                                                make("b", prn::PlaybackStatus::Paused, 0, 100)};
  const auto d = selector.update(both, 5000);
  PRN_CHECK(!d.changed);
  PRN_CHECK(selector.current_source() == "a");
}

PRN_TEST(selector_paused_source_does_not_keep_overlay_forever)
{
  prn::Selector selector;
  selector.update({make("a", prn::PlaybackStatus::Playing, 40, 100)}, 100);

  auto paused = std::vector<prn::NowPlayingState>{make("a", prn::PlaybackStatus::Paused, 0, 100)};
  const auto kept = selector.update(paused, 3099);
  PRN_CHECK(!kept.cleared);

  const auto cleared = selector.update(paused, 3101);
  PRN_CHECK(cleared.cleared);
  PRN_CHECK(selector.current_source().empty());
}

PRN_TEST(selector_keeps_source_while_player_switches_track)
{
  // Clicking a recommended video in the same tab pauses the old video and the
  // new media session shows up about 2.7 s later. The grace must span that
  // gap, otherwise the overlay blinks off and on on every track change.
  prn::Selector selector;
  selector.update({make("a", prn::PlaybackStatus::Playing, 40, 100)}, 100);

  auto paused = std::vector<prn::NowPlayingState>{make("a", prn::PlaybackStatus::Paused, 0, 100)};
  PRN_CHECK(!selector.update(paused, 2600).cleared);

  auto next = std::vector<prn::NowPlayingState>{make("a", prn::PlaybackStatus::Playing, 40, 2900)};
  const auto d = selector.update(next, 2900);
  PRN_CHECK(!d.cleared);
  PRN_CHECK(selector.current_source() == "a");
}

PRN_TEST(selector_finished_track_clears_with_stop_grace)
{
  prn::Selector selector;
  auto played = make("a", prn::PlaybackStatus::Playing, 40, 100);
  played.duration_ms = 200000;
  played.position_ms = 100;
  selector.update({played}, 100);

  auto ended = make("a", prn::PlaybackStatus::Paused, 0, 100);
  ended.duration_ms = 200000;
  ended.position_ms = 200000;

  const auto kept = selector.update({ended}, 899);
  PRN_CHECK(!kept.cleared);
  const auto cleared = selector.update({ended}, 901);
  PRN_CHECK(cleared.cleared);
}

