/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "test_framework.hpp"

#include "core/music_filter.hpp"
#include "core/lookup_process.hpp"
#include "core/track_text.hpp"
#include "core/youtube_music.hpp"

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
  PRN_CHECK(prn::classify_music(make(prn::SourceKind::Smtc, "Spotify.exe", "Spotify.exe")) ==
            prn::MusicVerdict::Music);
  PRN_CHECK(prn::classify_music(make(prn::SourceKind::HttpAdapter, "VLC", "vlc")) ==
            prn::MusicVerdict::Music);
  PRN_CHECK(prn::classify_music(make(prn::SourceKind::Smtc, "foobar2000", "foobar2000.exe")) ==
            prn::MusicVerdict::Music);
}

PRN_TEST(music_browser_track_needs_youtube_lookup)
{
  // Plain Firefox/LibreWolf expose no page URL, so the only way to tell a
  // youtube.com song from an ordinary video is YouTube's own metadata.
  auto st = make(prn::SourceKind::Smtc, "LibreWolf", "LibreWolf");
  PRN_CHECK(prn::classify_music(st) == prn::MusicVerdict::NeedsLookup);

  st.album = "Some Album";
  PRN_CHECK(prn::classify_music(st) == prn::MusicVerdict::Music);

  // A session without any metadata cannot be looked up at all.
  auto empty = make(prn::SourceKind::Smtc, "Chrome", "Chrome");
  empty.title.clear();
  empty.artist.clear();
  PRN_CHECK(prn::classify_music(empty) == prn::MusicVerdict::NotMusic);
}

PRN_TEST(music_mozilla_aumids_are_browsers)
{
  // LibreWolf, Firefox Developer Edition, Firefox and private windows report
  // opaque AUMIDs instead of a readable name. They must not fall through to
  // the "unknown app means music" branch.
  const char *const ids[] = {"83C1C0F3FA8524B1", "CA9422711AE1A81C",
                             "308046B0AF4A39CB",
                             "83C1C0F3FA8524B1;PrivateBrowsingAUMID"};
  for (const char *id : ids) {
    auto st = make(prn::SourceKind::Smtc, id, id);
    st.duration_ms = 82 * 60 * 1000;
    PRN_CHECK(prn::classify_music(st) == prn::MusicVerdict::NeedsLookup);
  }
}

PRN_TEST(music_player_video_type_is_rejected)
{
  // Windows classifies what a desktop player streams; a movie or a still
  // image is not something the overlay should show as music.
  auto movie = make(prn::SourceKind::HttpAdapter, "VLC", "vlc");
  movie.media_type = "video";
  PRN_CHECK(prn::classify_music(movie) == prn::MusicVerdict::NotMusic);

  movie.media_type = "image";
  PRN_CHECK(prn::classify_music(movie) == prn::MusicVerdict::NotMusic);

  movie.media_type = "music";
  PRN_CHECK(prn::classify_music(movie) == prn::MusicVerdict::Music);
}

PRN_TEST(music_extension_host_classifies_pages)
{
  auto music = make(prn::SourceKind::Extension, "Chrome", "music.youtube.com");
  PRN_CHECK(prn::classify_music(music) == prn::MusicVerdict::Music);

  // A plain youtube.com page without a category is delegated to the lookup.
  auto video = make(prn::SourceKind::Extension, "Chrome", "www.youtube.com");
  PRN_CHECK(prn::classify_music(video) == prn::MusicVerdict::NeedsLookup);

  auto spotify_web = make(prn::SourceKind::Extension, "Firefox", "open.spotify.com");
  PRN_CHECK(prn::classify_music(spotify_web) == prn::MusicVerdict::Music);

  auto unknown = make(prn::SourceKind::Extension, "Chrome", "news.example.com");
  PRN_CHECK(prn::classify_music(unknown) == prn::MusicVerdict::NotMusic);
}

PRN_TEST(music_extension_beats_album_heuristic)
{
  // A YouTube video that happens to publish an album must still be checked.
  auto video = make(prn::SourceKind::Extension, "Chrome", "youtube.com");
  video.album = "Not Music";
  PRN_CHECK(prn::classify_music(video) == prn::MusicVerdict::NeedsLookup);
}

PRN_TEST(music_youtube_category_decides)
{
  // When the extension reports the page category there is no need for a
  // network round-trip.
  auto song = make(prn::SourceKind::Extension, "Chrome", "www.youtube.com");
  song.genre = "Music";
  PRN_CHECK(prn::classify_music(song) == prn::MusicVerdict::Music);

  auto lower = make(prn::SourceKind::Extension, "Chrome", "youtube.com");
  lower.genre = " music ";
  PRN_CHECK(prn::classify_music(lower) == prn::MusicVerdict::Music);

  auto tutorial = make(prn::SourceKind::Extension, "Chrome", "youtube.com");
  tutorial.genre = "Education";
  PRN_CHECK(prn::classify_music(tutorial) == prn::MusicVerdict::NotMusic);

  // An album no longer turns an ordinary YouTube video into music.
  tutorial.album = "Some Album";
  PRN_CHECK(prn::classify_music(tutorial) == prn::MusicVerdict::NotMusic);
}

PRN_TEST(music_category_survives_smtc_merge)
{
  // The extension host and the SMTC session usually report the same track; the
  // system session wins but inherits the page host and category.
  auto song = make(prn::SourceKind::Smtc, "Chrome", "Chrome");
  song.web_host = "www.youtube.com";
  song.genre = "Music";
  PRN_CHECK(prn::classify_music(song) == prn::MusicVerdict::Music);

  auto video = make(prn::SourceKind::Smtc, "Chrome", "Chrome");
  video.web_host = "youtube.com";
  video.genre = "Gaming";
  PRN_CHECK(prn::classify_music(video) == prn::MusicVerdict::NotMusic);
}

PRN_TEST(youtube_title_normalization)
{
  PRN_CHECK(prn::normalize_title("  Hallow  Ghost — Dragon Fighter! ") ==
            "hallow ghost dragon fighter");
}

PRN_TEST(track_title_drops_repeated_artist)
{
  // Web players put the artist in both SMTC fields; the overlay would render
  // it twice. Only a leading "artist + separator" is removed.
  PRN_CHECK(prn::strip_artist_prefix(
                "Rick Astley - Never Gonna Give You Up (Official Video) (4K Remaster)",
                "Rick Astley") == "Never Gonna Give You Up (Official Video) (4K Remaster)");
  PRN_CHECK(prn::strip_artist_prefix("Rick Astley \u2014 Never Gonna Give You Up",
                                     "rick astley") == "Never Gonna Give You Up");
  PRN_CHECK(prn::strip_artist_prefix("Rick Astley: Keep Singing", "Rick Astley") ==
            "Keep Singing");

  // The artist is not a prefix of the title: nothing is removed.
  PRN_CHECK(prn::strip_artist_prefix("Vampyress - Order of the Dragon (full EP, 2021)",
                                     "DEATH FETISH") ==
            "Vampyress - Order of the Dragon (full EP, 2021)");
  // A raw word may normalise to several: "Jay-Z" -> "jay z".
  PRN_CHECK(prn::strip_artist_prefix("Jay-Z - 99 Problems", "Jay-Z") == "99 Problems");
  PRN_CHECK(prn::strip_artist_prefix("AC/DC - Thunderstruck", "AC/DC") == "Thunderstruck");
  // The separator may be glued to the last artist word.
  PRN_CHECK(prn::strip_artist_prefix("Rick Astley- Never Gonna Give You Up",
                                     "Rick Astley") == "Never Gonna Give You Up");
  // Glued typographic dash, no space around it.
  PRN_CHECK(prn::strip_artist_prefix("Rick Astley\u2014Never Gonna Give You Up",
                                     "Rick Astley") == "Never Gonna Give You Up");
  PRN_CHECK(prn::strip_artist_prefix("Kino-Gruppa Krovi", "Kino") == "Gruppa Krovi");
  // Without a separator the word after the artist is part of the title.
  PRN_CHECK(prn::strip_artist_prefix("Rick Astley Never Gonna Give You Up",
                                     "Rick Astley") == "Rick Astley Never Gonna Give You Up");
  PRN_CHECK(prn::strip_artist_prefix("Song", "Artist") == "Song");
}

PRN_TEST(track_title_variants_stay_one_track)
{
  // The exact rewrite LibreWolf reported while loading: same song, different
  // release words. Treating it as a new track restarted the entry animation.
  PRN_CHECK(prn::same_track_variant(
      "Never Gonna Give You Up (Official Video) (4K Remaster)",
      "Never Gonna Give You Up (Official Music Video)"));
  // Release words only: the visible title is identical.
  PRN_CHECK(prn::same_track_variant("Song (Official Lyric Video)", "Song (Audio)"));

  // Different songs of one release are never merged.
  PRN_CHECK(!prn::same_track_variant("Song Part 1", "Song Part 2"));
  PRN_CHECK(!prn::same_track_variant("Kino - Gruppa Krovi", "Kino - Zvezda"));
  // Long titles: the old 70 % overlap rule collapsed "Part 1" and "Part 2".
  PRN_CHECK(!prn::same_track_variant(
      "Now You're Gone - Part 1", "Now You're Gone - Part 2"));
  PRN_CHECK(!prn::same_track_variant(
      "Symphony No. 5 in C Minor", "Symphony No. 9 in D Minor"));
}

PRN_TEST(youtube_search_results_match_by_title)
{
  // A trimmed search answer in the shape YouTube returns (spaces after colons,
  // a Short before the regular videos and a trailing unrelated result). The
  // lengthText blocks are present but must not influence the match.
  const std::string json = R"({"contents":{"reelPlayerOverlayRenderer":{"videoId":"short1"}},"videoRenderer": {"videoId": "abc123", "thumbnail": {"thumbnails": []}, "title": {"runs": [{"text": "Hallow Ghost - Dragon Fighter", "navigationEndpoint": {"clickTrackingParams": "x"}}]}, "longBylineText": {"runs": [{"text": "Psychedelyck Wyzard", "navigationEndpoint": {}}]}, "lengthText": {"accessibility": {"accessibilityData": {"label": "4 minutes 12 seconds"}}, "simpleText": "4:12"}, "videoId": "abc123"}, "videoRenderer": {"videoId": "other9", "title": {"runs": [{"text": "Completely different"}]}, "longBylineText": {"runs": [{"text": "Someone"}]}, "lengthText": {"simpleText": "4:13"}}})";

  const auto items = prn::parse_search_results(json);
  PRN_CHECK(items.size() == 2);
  PRN_CHECK(items[0].video_id == "abc123");
  PRN_CHECK(items[0].title == "Hallow Ghost - Dragon Fighter");
  PRN_CHECK(items[0].channel == "Psychedelyck Wyzard");
  PRN_CHECK(items[1].video_id == "other9");

  const auto *match = prn::best_search_match(
      items, "Hallow Ghost - Dragon Fighter", "");
  PRN_CHECK(match != nullptr && match->video_id == "abc123");

  // The same track with the usual YouTube suffix still matches.
  match = prn::best_search_match(
      items, "Hallow Ghost - Dragon Fighter (Official Video)", "");
  PRN_CHECK(match != nullptr && match->video_id == "abc123");

  // Nothing similar in the results means the lookup cannot decide.
  PRN_CHECK(prn::best_search_match(items, "Some long unrelated title", "") ==
            nullptr);
}

PRN_TEST(youtube_search_results_match_renamed_release)
{
  // Real answer for a niche upload: the page title says "(full EP, 2021)",
  // while the result list offers the same release as "(Album, 2021)". Strict
  // containment cannot see that, so the shared-word fallback must pick it.
  const std::string json =
      R"json({"videoRenderer": {"videoId": "m1", "title": {"runs": [{"text": "Satanic Ritual Glorification - I & II (Album, 2021)"}]}, "longBylineText": {"runs": [{"text": "le.old.messiah"}]}}, "videoRenderer": {"videoId": "m2", "title": {"runs": [{"text": "Satanic Ritual Glorification - Mondo Occulto (Full album, 2025)"}]}, "longBylineText": {"runs": [{"text": "La Capitainerie"}]}}, "videoRenderer": {"videoId": "x1", "title": {"runs": [{"text": "Satanic Ritual Ep 6 | 7 Days to Die | Alpha 19 Gameplay"}]}, "longBylineText": {"runs": [{"text": "Marine Layer Gaming"}]}}})json";
  const auto items = prn::parse_search_results(json);
  PRN_CHECK(items.size() == 3);

  const auto *match = prn::best_search_match(
      items, "Satanic Ritual Glorification - II (full EP, 2021)", "DEATH FETISH");
  PRN_CHECK(match != nullptr && match->video_id == "m1");

  // A short title is never fuzzy-matched: there is not enough signal in it.
  PRN_CHECK(prn::best_search_match(items, "Satanic Ritual", "") == nullptr);
}

PRN_TEST(youtube_search_results_detect_music_badge)
{
  // Songs carry a MUSIC icon on the thumbnail; talk and gaming results carry
  // bucket, clock and expand icons instead. Only the exact type is a badge:
  // AUDIO_BADGE and the other overlay icons must not be mistaken for it.
  const std::string json =
      R"({"videoRenderer": {"videoId": "song1", "title": {"runs": [{"text": "Song"}]}, "longBylineText": {"runs": [{"text": "Artist"}]}, "thumbnailOverlays": [{"thumbnailOverlayHoverTextRenderer": {"text": {"simpleText": "Song"}, "icon": {"iconType": "MUSIC"}}}]}, "videoRenderer": {"videoId": "talk1", "title": {"runs": [{"text": "Talk"}]}, "longBylineText": {"runs": [{"text": "Host"}]}, "thumbnailOverlays": [{"thumbnailOverlayTimeStatusRenderer": {"text": {"simpleText": "1:02:03"}, "style": "DEFAULT"}}]}, "videoRenderer": {"videoId": "audio1", "title": {"runs": [{"text": "Audio"}]}, "longBylineText": {"runs": [{"text": "Channel"}]}, "thumbnailOverlays": [{"thumbnailOverlayToggleButtonRenderer": {"icon": {"iconType": "AUDIO_BADGE"}}}]}})";

  const auto items = prn::parse_search_results(json);
  PRN_CHECK(items.size() == 3);
  PRN_CHECK(items[0].music_badge);
  PRN_CHECK(!items[1].music_badge);
  PRN_CHECK(!items[2].music_badge);
}

PRN_TEST(youtube_music_video_types)
{
  PRN_CHECK(prn::music_video_type_is_music("MUSIC_VIDEO_TYPE_ATV"));
  PRN_CHECK(prn::music_video_type_is_music("MUSIC_VIDEO_TYPE_OMV"));
  PRN_CHECK(prn::music_video_type_is_music("MUSIC_VIDEO_TYPE_UGC"));
  PRN_CHECK(!prn::music_video_type_is_music("MUSIC_VIDEO_TYPE_PODCAST_EPISODE"));
  PRN_CHECK(!prn::music_video_type_is_music(""));
}

PRN_TEST(youtube_video_details_survive_a_truncated_player_response)
{
  // A body cap cuts the response somewhere after `videoDetails`; the prefix is
  // still valid JSON inside the object, so the lookup must read it anyway.
  const std::string json =
      R"({"playabilityStatus":{"status":"UNPLAYABLE"},"videoDetails":{"videoId":"abc123","lengthSeconds":"213","musicVideoType":"MUSIC_VIDEO_TYPE_OMV"},"streamingData":{"formats":[)";

  std::string object_json;
  PRN_CHECK(prn::extract_video_details(json, object_json));

  prn::YoutubeVideoDetails details;
  PRN_CHECK(prn::parse_video_details(object_json, details));
  PRN_CHECK(details.video_id == "abc123");
  PRN_CHECK(details.music_video_type == "MUSIC_VIDEO_TYPE_OMV");

  // A response without details, or one cut inside the object, is inconclusive.
  PRN_CHECK(!prn::extract_video_details(R"({"playabilityStatus":{}})", object_json));
  PRN_CHECK(!prn::extract_video_details(
      R"({"videoDetails":{"videoId":"abc123","title":"cut")", object_json));
}

PRN_TEST(lookup_helper_answer_is_parsed)
{
  // The helper is a separate process, so its answer arrives as text: the
  // verdict first, an optional diagnostic second, CRLF tolerated.
  prn::ExternalLookup answer;
  PRN_CHECK(prn::parse_helper_answer("music\n", answer));
  PRN_CHECK(answer.outcome == prn::LookupOutcome::Music);
  PRN_CHECK(answer.error.empty());

  PRN_CHECK(prn::parse_helper_answer("not-music\r\n", answer));
  PRN_CHECK(answer.outcome == prn::LookupOutcome::NotMusic);
  PRN_CHECK(answer.error.empty());

  PRN_CHECK(prn::parse_helper_answer(
      "unknown\nartist search: HTTP 0 (error 12002, send), 0 candidate(s)\n", answer));
  PRN_CHECK(answer.outcome == prn::LookupOutcome::Unknown);
  PRN_CHECK(answer.error == "artist search: HTTP 0 (error 12002, send), 0 candidate(s)");
  PRN_CHECK(!answer.transport_failure);

  // A network failure carries the marker on the third line; it is the only
  // unknown that may back off and later trip the circuit breaker.
  PRN_CHECK(prn::parse_helper_answer(
      "unknown\nartist search: HTTP 0 (error 12002, send), 0 candidate(s)\ntransport\n",
      answer));
  PRN_CHECK(answer.outcome == prn::LookupOutcome::Unknown);
  PRN_CHECK(answer.transport_failure);
  PRN_CHECK(prn::parse_helper_answer("unknown\ntransport\n", answer));
  PRN_CHECK(answer.transport_failure);
  PRN_CHECK(prn::parse_helper_answer("music\n", answer));
  PRN_CHECK(!answer.transport_failure);

  // A missing or unreadable answer must not be mistaken for a verdict, and a
  // diagnostic line alone is not one either.
  PRN_CHECK(!prn::parse_helper_answer("", answer));
  PRN_CHECK(!prn::parse_helper_answer("yes\n", answer));
  PRN_CHECK(!prn::parse_helper_answer("artist search failed\n", answer));
}

PRN_TEST(lookup_helper_delegation_can_be_disabled)
{
  // The helper disables delegation for itself, otherwise it would spawn
  // another helper for every lookup.
  PRN_CHECK(prn::external_lookup_enabled());
  prn::set_external_lookup_allowed(false);
  prn::ExternalLookup answer;
  PRN_CHECK(!prn::run_external_lookup("Some track", "Some artist", nullptr, answer));
  PRN_CHECK(answer.outcome == prn::LookupOutcome::Unknown);
  prn::set_external_lookup_allowed(true);
  PRN_CHECK(prn::external_lookup_enabled());
}

PRN_TEST(titles_with_diacritics_compare_equal)
{
  // SMTC reports "Kensho"; the YouTube upload is "Kenshō". A byte comparison
  // hid a real album, so Latin letters with diacritics fold to their base.
  PRN_CHECK(prn::normalize_title("Edelweiss - Kenshō (full album, 2026)") ==
            prn::normalize_title("Edelweiss - Kensho (full album, 2026)"));
  PRN_CHECK(prn::normalize_title("Motörhead - Ace of Spades") ==
            prn::normalize_title("Motorhead - Ace of Spades"));
  PRN_CHECK(prn::normalize_title("Sigur Rós") == prn::normalize_title("Sigur Ros"));
  // Non-Latin scripts stay byte-exact instead of being stripped.
  PRN_CHECK(prn::normalize_title("Кино - Группа крови") !=
            prn::normalize_title("Kino - Gruppa krovi"));
  PRN_CHECK(prn::normalize_title("Кино - Группа крови") !=
            prn::normalize_title(""));
}

PRN_TEST(diacritic_candidate_is_matched)
{
  prn::YoutubeCandidate item;
  item.video_id = "deadbeef001";
  item.title = "Edelweiss - Kenshō (full album, 2026)";
  item.channel = "DEATH FETISH";
  item.music_badge = true;
  const std::vector<prn::YoutubeCandidate> items{item};
  const prn::YoutubeCandidate *match =
      prn::best_search_match(items, "Edelweiss - Kensho (full album, 2026)", "DEATH FETISH");
  PRN_CHECK(match == &items[0]);
}

