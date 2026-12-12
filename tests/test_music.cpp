/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "test_framework.hpp"

#include "core/music_filter.hpp"

namespace {

prn::NowPlayingState make(prn::SourceKind kind, const char *app_name, const char *app_id)
{
  prn::NowPlayingState st;
  st.valid = true;
  st.kind = kind;
  st.app_name = app_name;
  st.app_id = app_id;
  st.source_id = (kind == prn::SourceKind::Extension ? "extension:" : "smtc:") + st.app_id;
  st.title = "Some track";
  return st;
}

} // namespace

PRN_TEST(music_desktop_players_always_count)
{
  PRN_CHECK(prn::looks_like_music(make(prn::SourceKind::Smtc, "Spotify.exe", "Spotify.exe")));
  PRN_CHECK(prn::looks_like_music(make(prn::SourceKind::HttpAdapter, "VLC", "vlc")));
  PRN_CHECK(prn::looks_like_music(make(prn::SourceKind::Smtc, "foobar2000", "foobar2000.exe")));
}

PRN_TEST(music_browser_video_without_album_is_rejected)
{
  auto st = make(prn::SourceKind::Smtc, "Chrome", "Chrome");
  PRN_CHECK(!prn::looks_like_music(st));

  st.album = "Some Album";
  PRN_CHECK(prn::looks_like_music(st));
}

PRN_TEST(music_extension_host_classifies_pages)
{
  auto music = make(prn::SourceKind::Extension, "Chrome", "music.youtube.com");
  PRN_CHECK(prn::looks_like_music(music));

  auto video = make(prn::SourceKind::Extension, "Chrome", "www.youtube.com");
  PRN_CHECK(!prn::looks_like_music(video));

  auto spotify_web = make(prn::SourceKind::Extension, "Firefox", "open.spotify.com");
  PRN_CHECK(prn::looks_like_music(spotify_web));

  auto unknown = make(prn::SourceKind::Extension, "Chrome", "news.example.com");
  PRN_CHECK(!prn::looks_like_music(unknown));
}

PRN_TEST(music_extension_beats_album_heuristic)
{
  // A YouTube video that happens to publish an album must still be a video.
  auto video = make(prn::SourceKind::Extension, "Chrome", "youtube.com");
  video.album = "Not Music";
  PRN_CHECK(!prn::looks_like_music(video));
}
