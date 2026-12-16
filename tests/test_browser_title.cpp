/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "test_framework.hpp"

#include "core/browser_title.hpp"
#include "core/lookup_process.hpp"
#include "core/youtube_music.hpp"

#include <string>
#include <vector>

namespace {

prn::YoutubeCandidate candidate(const char *video, const std::string &title,
                                const std::string &channel, int64_t length_ms)
{
  prn::YoutubeCandidate item;
  item.video_id = video;
  item.title = title;
  item.channel = channel;
  item.length_ms = length_ms;
  return item;
}

} // namespace

PRN_TEST(browser_title_strips_media_suffixes)
{
  std::string page;

  PRN_CHECK(prn::strip_media_page_suffix(
                "Satanic Ritual Glorification - II (full EP, 2021) - YouTube", page));
  PRN_CHECK(page == "Satanic Ritual Glorification - II (full EP, 2021)");

  // Windows uses the typographic dashes depending on the browser.
  PRN_CHECK(prn::strip_media_page_suffix("Track \xE2\x80\x94 YouTube", page));
  PRN_CHECK(page == "Track");
  PRN_CHECK(prn::strip_media_page_suffix("Track \xE2\x80\x93 YouTube", page));
  PRN_CHECK(page == "Track");

  // The music site has to win over the shorter suffix that is its prefix.
  PRN_CHECK(prn::strip_media_page_suffix("Track - YouTube Music", page));
  PRN_CHECK(page == "Track");

  // Unread-notification counters are not part of the page title, but a title
  // that starts with parentheses is.
  PRN_CHECK(prn::strip_media_page_suffix("(3) Song - YouTube", page));
  PRN_CHECK(page == "Song");
  PRN_CHECK(prn::strip_media_page_suffix("(Don't Fear) The Reaper - YouTube", page));
  PRN_CHECK(page == "(Don't Fear) The Reaper");

  // Firefox and LibreWolf append their product name after the site name.
  PRN_CHECK(prn::strip_media_page_suffix(
      "Turning Point's GoonGate Scandal - YouTube - LibreWolf", page));
  PRN_CHECK(page == "Turning Point's GoonGate Scandal");
}

PRN_TEST(browser_title_ignores_other_windows)
{
  std::string page;
  PRN_CHECK(!prn::strip_media_page_suffix("YouTube", page));
  PRN_CHECK(!prn::strip_media_page_suffix(" - YouTube", page));
  PRN_CHECK(!prn::strip_media_page_suffix("Twitch Developers - LibreWolf", page));
  PRN_CHECK(!prn::strip_media_page_suffix("", page));
  PRN_CHECK(page.empty());
}

PRN_TEST(browser_title_platform_enumeration_is_typo_free)
{
  // The test runner is not a browser: enumeration must refuse it instead of
  // returning captions of unrelated windows.
  std::vector<std::string> pages;
  PRN_CHECK(!prn::browser_page_titles(0, pages));
  PRN_CHECK(pages.empty());
}

PRN_TEST(music_length_text_parses)
{
  PRN_CHECK(prn::parse_length_ms("4:13") == 253000);
  PRN_CHECK(prn::parse_length_ms("17:40") == 1060000);
  PRN_CHECK(prn::parse_length_ms("1:22:05") == 4925000);
  PRN_CHECK(prn::parse_length_ms("0:59") == 59000);
  PRN_CHECK(prn::parse_length_ms("34:09") == 2049000);
  PRN_CHECK(prn::parse_length_ms("") == 0);
  PRN_CHECK(prn::parse_length_ms("LIVE") == 0);
  PRN_CHECK(prn::parse_length_ms("1:2:3:4") == 0);
  PRN_CHECK(prn::parse_length_ms("-4:13") == 0);
}

PRN_TEST(music_search_results_carry_lengths)
{
  const std::string json = R"re({"contents":[
    {"videoRenderer":{"videoId":"s84qYhW8lMU",
      "title":{"runs":[{"text":"Satanic Ritual Glorification - II (full EP, 2021)"}]},
      "longBylineText":{"runs":[{"text":"DEATH FETISH"}]},
      "lengthText":{"accessibility":{"accessibilityData":{"label":"17:40"}},"simpleText":"17:40"}
    }},
    {"videoRenderer":{"videoId":"w6cowctd09w",
      "title":{"runs":[{"text":"Dracula - Open Graves at Midnight (full demo, 2013)"}]},
      "longBylineText":{"runs":[{"text":"DEATH FETISH"}]}
    }}
  ]})re";
  const auto items = prn::parse_search_results(json);
  PRN_CHECK(items.size() == 2);
  PRN_CHECK(items[0].length_ms == 1060000);
  PRN_CHECK(items[0].channel == "DEATH FETISH");
  // A renderer without the length badge stays 0 and can never confirm a video.
  PRN_CHECK(items[1].length_ms == 0);
}

PRN_TEST(music_page_identity_needs_title_and_length)
{
  const auto playing = candidate("s84qYhW8lMU", "Satanic Ritual Glorification - II (full EP, 2021)",
                                 "DEATH FETISH", 1060000);
  const auto other = candidate("w6cowctd09w", "Dracula - Open Graves at Midnight (full demo, 2013)",
                               "DEATH FETISH", 852000);

  // Same title, same length (the media session rounds): the video is known.
  std::vector<prn::YoutubeCandidate> items{playing};
  const auto matched = prn::identify_page_candidate(
      items, "Satanic Ritual Glorification - II (full EP, 2021)", "DEATH FETISH", 1060021);
  PRN_CHECK(matched.verdict == prn::IdentifyVerdict::Matched);
  PRN_CHECK(matched.resolved_title == playing.title);

  // The caption names the video, the length says it is another copy: a tab
  // that is not playing must not win.
  const auto mismatch = prn::identify_page_candidate(
      items, "Satanic Ritual Glorification - II (full EP, 2021)", "DEATH FETISH", 852000);
  PRN_CHECK(mismatch.verdict == prn::IdentifyVerdict::Mismatched);
  PRN_CHECK(mismatch.resolved_title.empty());

  // Neither a missing length nor a missing session length decides anything.
  std::vector<prn::YoutubeCandidate> no_length{candidate("x", playing.title, "DEATH FETISH", 0)};
  PRN_CHECK(prn::identify_page_candidate(no_length, playing.title, "DEATH FETISH", 1060021)
                .verdict == prn::IdentifyVerdict::Unknown);
  PRN_CHECK(prn::identify_page_candidate(items, playing.title, "DEATH FETISH", 0).verdict ==
            prn::IdentifyVerdict::Unknown);

  // An unrelated video with the right length proves nothing either.
  std::vector<prn::YoutubeCandidate> unrelated{other};
  PRN_CHECK(prn::identify_page_candidate(unrelated, playing.title, "DEATH FETISH", 1060021)
                .verdict == prn::IdentifyVerdict::Unknown);
}

PRN_TEST(music_page_identity_prefers_the_channel)
{
  const auto from_channel = candidate("a", "Same Title", "DEATH FETISH", 1060000);
  const auto from_cover = candidate("b", "Same Title", "Cover Band", 1060000);
  std::vector<prn::YoutubeCandidate> items{from_cover, from_channel};
  const auto identity =
      prn::identify_page_candidate(items, "Same Title", "DEATH FETISH", 1060021);
  PRN_CHECK(identity.verdict == prn::IdentifyVerdict::Matched);
  PRN_CHECK(identity.resolved_title == "Same Title");
}

PRN_TEST(lookup_identify_answer_parses)
{
  prn::ExternalIdentify answer;

  PRN_CHECK(prn::parse_identify_answer("identified\nSatanic Ritual Glorification - II\n", answer));
  PRN_CHECK(answer.verdict == prn::IdentifyVerdict::Matched);
  PRN_CHECK(answer.title == "Satanic Ritual Glorification - II");
  PRN_CHECK(!answer.transport_failure);

  PRN_CHECK(!prn::parse_identify_answer("identified\n", answer));

  PRN_CHECK(prn::parse_identify_answer("mismatched\n", answer));
  PRN_CHECK(answer.verdict == prn::IdentifyVerdict::Mismatched);
  PRN_CHECK(answer.title.empty());

  PRN_CHECK(prn::parse_identify_answer("unidentified\nno candidate\n", answer));
  PRN_CHECK(answer.verdict == prn::IdentifyVerdict::Unknown);
  PRN_CHECK(answer.error == "no candidate");
  PRN_CHECK(!answer.transport_failure);

  PRN_CHECK(prn::parse_identify_answer("unidentified\nno candidate\ntransport\n", answer));
  PRN_CHECK(answer.transport_failure);

  // An older helper answers an identify request with a music verdict.
  PRN_CHECK(!prn::parse_identify_answer("music\n", answer));
}
