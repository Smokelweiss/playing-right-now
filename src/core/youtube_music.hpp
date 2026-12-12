/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * YouTube music lookup. Windows gives a browser session only the title,
 * channel, album and duration; Firefox/LibreWolf do not pass the page category
 * (or even the URL) to SMTC. YouTube itself classifies every video it hosts:
 * the YouTube Music player response carries `musicVideoType`
 * (MUSIC_VIDEO_TYPE_ATV / OMV / UGC). The lookup searches youtube.com by the
 * playing title, verifies the result by duration, and reads that field.
 *
 * Only the track title/artist leave the machine; no cookies, accounts or
 * browsing history are involved. Definitive answers are cached per track;
 * transient failures back off and eventually trip a circuit breaker so a
 * blocked or throttled YouTube cannot stall the overlay forever.
 *
 * HTTPS is available only on Windows (WinHTTP). Elsewhere the lookup reports
 * NotMusic without a request, matching the documented platform limitation.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace prn {

struct YoutubeCandidate {
  std::string video_id;
  std::string title;
  std::string channel;
  int64_t length_ms{0};
};

enum class LookupOutcome {
  Music,     // YouTube says the video is music.
  NotMusic,  // YouTube says it is not music.
  Unknown    // Could not ask or the answer was inconclusive.
};

// Lowercases ASCII, turns punctuation and Unicode dashes into spaces and
// collapses whitespace. UTF-8 bytes are preserved so non-Latin titles still
// compare.
std::string normalize_title(const std::string &text);

// Parses "4:13" or "1:22:05" into milliseconds; 0 when the text has none.
int64_t clock_to_ms(const std::string &text);

// Extracts regular video results from a (possibly truncated) search answer.
// Shorts and other renderers are skipped; a candidate without a duration is
// ignored because it cannot be told apart from a different video.
std::vector<YoutubeCandidate> parse_search_results(const std::string &json);

// Picks the candidate whose title matches the playing title and whose duration
// is within a few seconds of the SMTC duration. Returns nullptr when nothing
// matches; the channel is used as a tie-breaker, not as a requirement.
const YoutubeCandidate *best_search_match(const std::vector<YoutubeCandidate> &items,
                                          const std::string &title,
                                          const std::string &artist,
                                          int64_t duration_ms);

// True for YouTube's music types; podcasts and unknown types are not music.
bool music_video_type_is_music(const std::string &type);

struct YoutubeVideoDetails {
  std::string video_id;
  std::string music_video_type; // empty when YouTube published none
  int64_t length_ms{0};
};

// Copies the `videoDetails` object out of a player response. The response may
// be truncated at a body cap, so a prefix is searched and only that object is
// parsed instead of the whole document.
bool extract_video_details(const std::string &json, std::string &object_json);

// Reads videoId, musicVideoType and lengthSeconds from the extracted object.
bool parse_video_details(const std::string &object_json, YoutubeVideoDetails &out);

class YoutubeMusicLookup {
 public:
  // Blocking; call from the polling thread only. `cancel` (optional) lets the
  // caller abandon a lookup when the OBS source is shutting down.
  LookupOutcome lookup_music(const std::string &title, const std::string &artist,
                             int64_t duration_ms,
                             const std::atomic<bool> *cancel = nullptr);

  bool is_music(const std::string &title, const std::string &artist,
                int64_t duration_ms,
                const std::atomic<bool> *cancel = nullptr)
  {
    return lookup_music(title, artist, duration_ms, cancel) == LookupOutcome::Music;
  }

 private:
  struct CacheEntry {
    LookupOutcome outcome{LookupOutcome::Unknown};
    int64_t retry_after_ms{0}; // 0 = answer is definitive
    int64_t last_used{0};
  };

  int64_t next_retry_ms(int64_t now, bool conclusive);

  std::map<std::string, CacheEntry> cache_;
  int64_t tick_{0};
  int consecutive_failures_{0};
  int64_t suspended_until_ms_{0};
};

} // namespace prn
