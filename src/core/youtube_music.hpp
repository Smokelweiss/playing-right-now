/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * YouTube music lookup. Windows gives a browser session only the title,
 * channel and album; Firefox/LibreWolf do not pass the page category (or even
 * the URL) to SMTC. YouTube itself classifies every video it hosts: the
 * YouTube itself classifies every video it hosts: search answers mark songs
 * with a MUSIC icon on the thumbnail, and the YouTube Music player response
 * carries `musicVideoType` (MUSIC_VIDEO_TYPE_ATV / OMV / UGC). The lookup
 * searches youtube.com by the playing title and artist (falling back to the
 * title alone when the artist-qualified query yields no result), then accepts
 * a candidate when the badge is present or that field says music.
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
  // Search results mark songs with a MUSIC icon on the thumbnail; verified to
  // agree with YouTube Music's `musicVideoType` on music videos, podcasts,
  // tutorials and ambient videos. A badge is enough to accept the track
  // without asking the player; its absence says nothing.
  bool music_badge{false};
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
// Used only by tests and diagnostics that still show a clip length.

// Extracts regular video results from a (possibly truncated) search answer.
// Shorts and other renderers are skipped; a candidate without a video id is
// ignored.
std::vector<YoutubeCandidate> parse_search_results(const std::string &json);

// Picks the candidate whose title matches the playing title. Returns nullptr
// when nothing matches; the channel is used as a tie-breaker, not as a
// requirement. Track duration is deliberately not compared: SMTC and YouTube
// often disagree on it and a length mismatch must not hide a song.
const YoutubeCandidate *best_search_match(const std::vector<YoutubeCandidate> &items,
                                          const std::string &title,
                                          const std::string &artist);

// True for YouTube's music types; podcasts and unknown types are not music.
bool music_video_type_is_music(const std::string &type);

struct YoutubeVideoDetails {
  std::string video_id;
  std::string music_video_type; // empty when YouTube published none
};

// Copies the `videoDetails` object out of a player response. The response may
// be truncated at a body cap, so a prefix is searched and only that object is
// parsed instead of the whole document.
bool extract_video_details(const std::string &json, std::string &object_json);

// Reads videoId and musicVideoType from the extracted object.
bool parse_video_details(const std::string &object_json, YoutubeVideoDetails &out);

class YoutubeMusicLookup {
 public:
  // Blocking; call from the polling thread only. `cancel` (optional) lets the
  // caller abandon a lookup when the OBS source is shutting down.
  LookupOutcome lookup_music(const std::string &title, const std::string &artist,
                             const std::atomic<bool> *cancel = nullptr);

  bool is_music(const std::string &title, const std::string &artist,
                const std::atomic<bool> *cancel = nullptr)
  {
    return lookup_music(title, artist, cancel) == LookupOutcome::Music;
  }

  // Why the last Unknown answer happened. Empty after a conclusive answer.
  // Written and read on the polling thread, so no locking is needed.
  const std::string &last_error() const { return last_error_; }

  // True when the last Unknown answer came from a request that never reached
  // YouTube (transport error, HTTP failure, timeout). Only such failures may
  // trip the circuit breaker; "no confident match" is not a network problem.
  bool last_unknown_was_transport() const { return last_unknown_transport_; }

 private:
  struct CacheEntry {
    LookupOutcome outcome{LookupOutcome::Unknown};
    int64_t retry_after_ms{0}; // 0 = answer is definitive
    int64_t last_used{0};
    std::string error; // diagnostic of the answer, so a cached Unknown explains itself
    bool transport{false}; // cached Unknown came from a network failure
  };

  // `transport_failure` separates "YouTube could not be asked" from "YouTube
  // answered but neither title nor player matched". Only the former backs off.
  int64_t next_retry_ms(int64_t now, bool conclusive, bool transport_failure);

  std::map<std::string, CacheEntry> cache_;
  int64_t tick_{0};
  int consecutive_failures_{0};
  int64_t suspended_until_ms_{0};
  std::string last_error_;
  bool last_unknown_transport_{false};
};

} // namespace prn
