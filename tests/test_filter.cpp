/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "test_framework.hpp"

#include "core/filter.hpp"

namespace {

prn::NowPlayingState make(const char *source_id, const char *app_id, const char *app_name)
{
  prn::NowPlayingState st;
  st.valid = true;
  st.source_id = source_id;
  st.app_id = app_id;
  st.app_name = app_name;
  st.title = "Track";
  return st;
}

} // namespace

PRN_TEST(filter_empty_matches_everything)
{
  const auto st = make("smtc:spotify.exe", "Spotify.exe", "Spotify");
  PRN_CHECK(prn::source_matches(st, ""));
  PRN_CHECK(prn::source_matches(st, "   ,  "));
}

PRN_TEST(filter_matches_app_id_and_source_id_case_insensitively)
{
  const auto st = make("smtc:Spotify.exe", "Spotify.exe", "Spotify");
  PRN_CHECK(prn::source_matches(st, "spotify"));
  PRN_CHECK(prn::source_matches(st, "SPOTIFY.EXE"));
  PRN_CHECK(prn::source_matches(st, "smtc:spotify.*"));
}

PRN_TEST(filter_supports_comma_separated_list)
{
  const auto st = make("smtc:vlc.exe", "vlc.exe", "VLC media player");
  PRN_CHECK(prn::source_matches(st, "spotify, vlc"));
  PRN_CHECK(!prn::source_matches(st, "spotify, foobar"));
}

PRN_TEST(filter_wildcards)
{
  const auto st = make("smtc:firefox.exe", "Firefox.exe", "Mozilla Firefox");
  PRN_CHECK(prn::source_matches(st, "*.exe"));
  PRN_CHECK(prn::source_matches(st, "mozilla*"));
  PRN_CHECK(prn::source_matches(st, "f?refox.exe"));
  PRN_CHECK(!prn::source_matches(st, "chrome*"));
}

PRN_TEST(filter_no_match)
{
  const auto st = make("smtc:vlc.exe", "vlc.exe", "VLC");
  PRN_CHECK(!prn::source_matches(st, "spotify"));
}
