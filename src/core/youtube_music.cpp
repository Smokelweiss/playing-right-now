/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/youtube_music.hpp"

#include "core/http_client.hpp"
#include "core/json_lite.hpp"
#include "core/lookup_process.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <regex>
#include <string>

namespace prn {

namespace {

// Public web API key embedded in youtube.com pages. It is not tied to an
// account and has been stable for years; the request still needs a realistic
// client context below.
constexpr const char *kSearchUrl =
    "https://www.youtube.com/youtubei/v1/search?key="
    "AIzaSyAO_FJ2SlqU8Q4STEHLGCilw_Y9_11qcW8";
constexpr const char *kPlayerUrl =
    "https://music.youtube.com/youtubei/v1/player?key="
    "AIzaSyAO_FJ2SlqU8Q4STEHLGCilw_Y9_11qcW8";
// Upper bound for one HTTP request; the WinHTTP adapter splits it into
// connect/send/receive budgets so one call cannot stall for four times this.
// Per attempt, not per operation: the HTTP layer hands the remaining budget to
// each WinHTTP step. The lookup runs on a background worker thread, so a
// generous timeout only delays the overlay, never the render. A request that
// fails at the transport level is retried once over a direct connection, so a
// track may cost two attempts.
constexpr int kTimeoutMs = 6000;
// A renderer block is roughly 30 KiB in the pretty-printed response. 512 KiB
// covers the first ~15 results, which is where a niche title normally sits.
constexpr std::size_t kSearchCap = 512u * 1024u;
// `videoDetails` appears in the first few kilobytes; the cap only protects
// against a huge `streamingData` block. The details are extracted by prefix
// balancing, so truncation after them is harmless.
constexpr std::size_t kPlayerCap = 128u * 1024u;
constexpr std::size_t kMaxCandidates = 40000u;
constexpr std::size_t kMaxCache = 256;

#if defined(_WIN32)
// WinHTTP is the only TLS client compiled into the plugin.
constexpr bool kLookupSupported = true;
#else
constexpr bool kLookupSupported = false;
#endif

int64_t now_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool hex4(const std::string &text, std::size_t pos, std::uint32_t &value)
{
  if (pos + 4 > text.size())
    return false;
  value = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    const char c = text[pos + i];
    value <<= 4;
    if (c >= '0' && c <= '9')
      value |= static_cast<std::uint32_t>(c - '0');
    else if (c >= 'a' && c <= 'f')
      value |= static_cast<std::uint32_t>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F')
      value |= static_cast<std::uint32_t>(c - 'A' + 10);
    else
      return false;
  }
  return true;
}

void append_utf8(std::string &out, std::uint32_t codepoint)
{
  if (codepoint <= 0x7F) {
    out += static_cast<char>(codepoint);
  } else if (codepoint <= 0x7FF) {
    out += static_cast<char>(0xC0 | (codepoint >> 6));
    out += static_cast<char>(0x80 | (codepoint & 0x3F));
  } else if (codepoint <= 0xFFFF) {
    out += static_cast<char>(0xE0 | (codepoint >> 12));
    out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (codepoint & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (codepoint >> 18));
    out += static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (codepoint & 0x3F));
  }
}

std::string json_unescape(const std::string &value)
{
  std::string out;
  out.reserve(value.size());
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (value[i] != '\\' || i + 1 >= value.size()) {
      out += value[i];
      continue;
    }
    const char esc = value[++i];
    switch (esc) {
    case '"':
      out += '"';
      break;
    case '\\':
      out += '\\';
      break;
    case '/':
      out += '/';
      break;
    case 'b':
      out += '\b';
      break;
    case 'f':
      out += '\f';
      break;
    case 'n':
      out += '\n';
      break;
    case 'r':
      out += '\r';
      break;
    case 't':
      out += '\t';
      break;
    case 'u': {
      std::uint32_t codepoint = 0;
      if (!hex4(value, i + 1, codepoint)) {
        out += "\\u";
        break;
      }
      i += 4;
      if (codepoint >= 0xD800 && codepoint <= 0xDBFF && i + 6 < value.size() &&
          value[i + 1] == '\\' && value[i + 2] == 'u') {
        std::uint32_t low = 0;
        if (hex4(value, i + 3, low) && low >= 0xDC00 && low <= 0xDFFF) {
          codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00);
          i += 6;
        }
      }
      // A lone surrogate is not valid UTF-8; skip it rather than emit CESU-8.
      if (codepoint < 0xD800 || codepoint > 0xDFFF)
        append_utf8(out, codepoint);
      break;
    }
    default:
      out += esc;
      break;
    }
  }
  return out;
}

std::string first_capture(const std::string &text, const std::regex &pattern)
{
  std::smatch match;
  if (std::regex_search(text, match, pattern) && match.size() > 1)
    return match[1].str();
  return {};
}

bool type_is_definitely_not_music(const std::string &type)
{
  // No type means YouTube itself does not treat the video as music (verified
  // on ordinary gaming/education videos). Podcast episodes are music-adjacent
  // but must not appear on a music overlay.
  return type.empty() || type == "MUSIC_VIDEO_TYPE_PODCAST_EPISODE";
}

} // namespace

std::string normalize_title(const std::string &text)
{
  std::string out;
  out.reserve(text.size());
  bool pending_space = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      if (std::isalnum(c)) {
        if (pending_space && !out.empty())
          out += ' ';
        pending_space = false;
        out += static_cast<char>(std::tolower(c));
      } else {
        pending_space = true;
      }
      continue;
    }
    // Unicode dashes, quotes and the ellipsis (U+2010..U+203F), and the
    // no-break space: uploaders and the OS rarely use the same one, so they
    // must not make two equal titles look different.
    if (c == 0xE2 && i + 2 < text.size() &&
        static_cast<unsigned char>(text[i + 1]) == 0x80) {
      const unsigned char third = static_cast<unsigned char>(text[i + 2]);
      if (third >= 0x90 && third <= 0xBF) {
        pending_space = true;
        i += 2;
        continue;
      }
    }
    if (c == 0xC2 && i + 1 < text.size() &&
        static_cast<unsigned char>(text[i + 1]) == 0xA0) {
      pending_space = true;
      ++i;
      continue;
    }
    if (pending_space && !out.empty())
      out += ' ';
    pending_space = false;
    out += static_cast<char>(c);
  }
  return out;
}


std::vector<YoutubeCandidate> parse_search_results(const std::string &json)
{
  static const std::regex kVideoId(R"re("videoId"\s*:\s*"([^"]+)")re");
  static const std::regex kTitle(
      R"re("title"\s*:\s*\{\s*"runs"\s*:\s*\[\s*\{\s*"text"\s*:\s*"((?:[^"\\]|\\.)*)")re");
  static const std::regex kChannel(
      R"re("(?:longBylineText|ownerText|shortBylineText)"\s*:\s*\{\s*"runs"\s*:\s*\[\s*\{\s*"text"\s*:\s*"((?:[^"\\]|\\.)*)")re");
  static const std::regex kMusicBadge(R"re("iconType"\s*:\s*"MUSIC")re");

  std::vector<YoutubeCandidate> out;
  const std::string marker = "\"videoRenderer\":";
  std::size_t pos = 0;
  while ((pos = json.find(marker, pos)) != std::string::npos) {
    std::size_t brace = pos + marker.size();
    while (brace < json.size() &&
           std::isspace(static_cast<unsigned char>(json[brace])))
      ++brace;
    if (brace >= json.size() || json[brace] != '{') {
      pos = brace;
      continue;
    }

    std::size_t next = json.find(marker, brace + 1);
    const std::size_t end =
        next == std::string::npos
            ? std::min(json.size(), brace + kMaxCandidates)
            : next;
    const std::string block = json.substr(brace, end - brace);
    pos = end;

    YoutubeCandidate item;
    item.video_id = first_capture(block, kVideoId);
    item.title = json_unescape(first_capture(block, kTitle));
    item.channel = json_unescape(first_capture(block, kChannel));
    item.music_badge = std::regex_search(block, kMusicBadge);
    if (!item.video_id.empty())
      out.push_back(std::move(item));
  }
  return out;
}

const YoutubeCandidate *best_search_match(const std::vector<YoutubeCandidate> &items,
                                          const std::string &title,
                                          const std::string &artist)
{
  const std::string playing = normalize_title(title);
  const std::string performer = normalize_title(artist);
  const YoutubeCandidate *best = nullptr;
  int best_score = -1;

  for (const auto &item : items) {
    if (item.video_id.empty())
      continue;

    const std::string candidate = normalize_title(item.title);
    if (candidate.empty() || playing.empty())
      continue;

    // An exact title is the strongest signal. A contained title is accepted
    // only when it is a substantial part of the playing title (e.g. "Song
    // (Official Video)" contains "Song"), never a one-word fragment that
    // happens to occur inside a long unrelated title.
    int score = 0;
    if (candidate == playing) {
      score += 5;
    } else if (candidate.find(playing) != std::string::npos) {
      score += 3;
    } else if (playing.find(candidate) != std::string::npos &&
               candidate.size() * 2 >= playing.size()) {
      score += 2;
    } else {
      continue;
    }

    if (!performer.empty() && !item.channel.empty()) {
      const std::string channel = normalize_title(item.channel);
      if (channel == performer || channel.find(performer) != std::string::npos ||
          performer.find(channel) != std::string::npos)
        score += 4;
    }
    if (score > best_score) {
      best = &item;
      best_score = score;
    }
  }
  return best;
}

bool music_video_type_is_music(const std::string &type)
{
  return type == "MUSIC_VIDEO_TYPE_ATV" || type == "MUSIC_VIDEO_TYPE_OMV" ||
         type == "MUSIC_VIDEO_TYPE_UGC";
}

bool extract_video_details(const std::string &json, std::string &object_json)
{
  const std::string key = "\"videoDetails\"";
  const std::size_t key_pos = json.find(key);
  if (key_pos == std::string::npos)
    return false;
  std::size_t pos = key_pos + key.size();
  while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
    ++pos;
  if (pos >= json.size() || json[pos] != ':')
    return false;
  ++pos;
  while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
    ++pos;
  if (pos >= json.size() || json[pos] != '{')
    return false;

  const std::size_t start = pos;
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (; pos < json.size(); ++pos) {
    const char c = json[pos];
    if (in_string) {
      if (escaped)
        escaped = false;
      else if (c == '\\')
        escaped = true;
      else if (c == '"')
        in_string = false;
      continue;
    }
    if (c == '"')
      in_string = true;
    else if (c == '{')
      ++depth;
    else if (c == '}' && --depth == 0) {
      object_json = json.substr(start, pos - start + 1);
      return true;
    }
  }
  return false;
}

bool parse_video_details(const std::string &object_json, YoutubeVideoDetails &out)
{
  jsonlite::Value root;
  if (!jsonlite::parse(object_json, root) || !root.is_object())
    return false;

  out.video_id = root.get_string("videoId");
  out.music_video_type = root.get_string("musicVideoType");
  return true;
}

int64_t YoutubeMusicLookup::next_retry_ms(int64_t now, bool conclusive)
{
  if (conclusive) {
    consecutive_failures_ = 0;
    suspended_until_ms_ = 0;
    return 0;
  }
  ++consecutive_failures_;
  // After a few failures, stop touching the network entirely for a while.
  // The pause grows so a blocked YouTube is not hammered, but a temporary
  // outage still recovers within minutes.
  if (consecutive_failures_ >= 3) {
    suspended_until_ms_ = now + std::min<int64_t>(30000LL * consecutive_failures_, 300000);
  }
  const int shift = std::min(consecutive_failures_ - 1, 5);
  const int64_t delay = std::min<int64_t>(10000LL << shift, 300000);
  return std::max(now + delay, suspended_until_ms_);
}

LookupOutcome YoutubeMusicLookup::lookup_music(const std::string &title,
                                               const std::string &artist,
                                               const std::atomic<bool> *cancel)
{
  const std::string normalized_title = normalize_title(title);
  if (normalized_title.empty())
    return LookupOutcome::NotMusic;

  const std::string key = normalized_title + '\x1f' + normalize_title(artist);
  const int64_t now = now_ms();
  ++tick_;

  const auto cached = cache_.find(key);
  if (cached != cache_.end()) {
    cached->second.last_used = tick_;
    if (cached->second.retry_after_ms == 0 || now < cached->second.retry_after_ms)
      return cached->second.outcome;
  }

  LookupOutcome outcome = LookupOutcome::Unknown;
  bool conclusive = false;

  // Diagnostics for the "stays hidden" log line. Written on the polling thread
  // only, like the cache itself.
  struct SearchAnswer {
    bool ok{false};
    int status{0};
    int error{0};
    std::string stage;
    int elapsed_ms{0};
    std::size_t count{0};
  };
  SearchAnswer first_answer;
  SearchAnswer title_answer;
  bool title_search_ran = false;
  int player_status = 0;
  int player_error = 0;
  std::string player_stage;
  int player_elapsed_ms = 0;
  bool had_match = false;
  std::string matched_video;

  ExternalLookup external;
  std::string external_error;

  if (!kLookupSupported) {
    // No TLS client on this platform; the documented behaviour is to hide the
    // ambiguous track instead of retrying forever.
    outcome = LookupOutcome::NotMusic;
    conclusive = true;
  } else if (now < suspended_until_ms_) {
    // Circuit breaker: answer instantly while YouTube is considered down.
    cache_[key] = {LookupOutcome::Unknown, suspended_until_ms_, tick_};
    return LookupOutcome::Unknown;
  } else if (external_lookup_enabled() &&
             run_external_lookup(title, artist, cancel, external)) {
    // The helper runs the very same lookup in a separate process. It exists
    // because a VPN split tunnel keeps obs64.exe off the tunnel by image path,
    // which leaves OBS without the DNS and route the browser uses; a child has
    // its own path and is not excluded. When the helper is absent (older
    // install, another platform) the lookup simply happens in-process below.
    outcome = external.outcome;
    conclusive = outcome != LookupOutcome::Unknown;
    if (outcome == LookupOutcome::Unknown)
      external_error = "helper: " +
                       (external.error.empty() ? std::string("no diagnosis")
                                               : external.error);
  } else if (cancel && cancel->load()) {
    return LookupOutcome::Unknown;
  } else {
    // The artist is normally the channel name and helps the search rank the
    // right upload first. Some artist names also make YouTube answer with a
    // gate page instead of results ("Confirm your age" for a word in the
    // channel name), so a title-only search is the fallback when the
    // artist-qualified one yields no match. The fallback only runs after a
    // successful request, never when the network itself failed.
    auto search = [&](const std::string &query, SearchAnswer &answer_out) {
      std::string search_body =
          R"({"context":{"client":{"clientName":"WEB","clientVersion":"2.20241201.00.00","hl":"en","gl":"US"}},"query":")";
      search_body += jsonlite::escape(query);
      search_body += R"(","params":"EgIQAQ%3D%3D"})";

      const HttpResult answer =
          http_post_json(kSearchUrl, search_body, kTimeoutMs, kSearchCap, cancel);
      answer_out.status = answer.status;
      answer_out.error = answer.error_code;
      answer_out.stage = answer.stage;
      answer_out.elapsed_ms = answer.elapsed_ms;
      answer_out.ok = answer.ok();
      if (!answer_out.ok)
        return std::vector<YoutubeCandidate>{};
      auto found = parse_search_results(answer.body);
      answer_out.count = found.size();
      return found;
    };

    const std::string query = artist.empty() ? title : artist + " " + title;
    std::vector<YoutubeCandidate> items = search(query, first_answer);
    if (cancel && cancel->load())
      return LookupOutcome::Unknown;

    const YoutubeCandidate *match = best_search_match(items, title, artist);
    if (!match && first_answer.ok && !artist.empty()) {
      items = search(title, title_answer);
      title_search_ran = true;
      if (cancel && cancel->load())
        return LookupOutcome::Unknown;
      match = best_search_match(items, title, artist);
    }

    if (match) {
      had_match = true;
      matched_video = match->video_id;
      if (cancel && cancel->load())
        return LookupOutcome::Unknown;

      // The search answer already carries YouTube's own music mark for songs.
      // Trusting it saves the player request and gives an instant verdict;
      // when the badge is absent the player is still asked, because a niche
      // song may lack the badge while remaining real music.
      if (match->music_badge) {
        outcome = LookupOutcome::Music;
        conclusive = true;
      } else {
        std::string player_body =
            R"({"context":{"client":{"clientName":"WEB_REMIX","clientVersion":"1.20241201.00.00","hl":"en","gl":"US"}},"videoId":")";
        player_body += match->video_id;
        player_body += R"("})";

        const HttpResult player =
            http_post_json(kPlayerUrl, player_body, kTimeoutMs, kPlayerCap, cancel);
        player_status = player.status;
        player_error = player.error_code;
        player_stage = player.stage;
        player_elapsed_ms = player.elapsed_ms;
        if (cancel && cancel->load())
          return LookupOutcome::Unknown;

        if (player.ok()) {
          std::string details_json;
          YoutubeVideoDetails details;
          if (extract_video_details(player.body, details_json) &&
              parse_video_details(details_json, details)) {
            if ((details.video_id.empty() || details.video_id == match->video_id)) {
              if (music_video_type_is_music(details.music_video_type)) {
                outcome = LookupOutcome::Music;
                conclusive = true;
              } else if (type_is_definitely_not_music(details.music_video_type)) {
                outcome = LookupOutcome::NotMusic;
                conclusive = true;
              }
              // An unrecognized type stays Unknown: a new music type must not
              // be cached as "not music" forever.
            }
          }
        }
      }
    }
  }

  last_error_.clear();
  if (outcome == LookupOutcome::Unknown) {
    char detail[512];
    if (!external_error.empty()) {
      last_error_ = external_error;
    } else if (had_match) {
      std::snprintf(detail, sizeof(detail),
                    "matched %s, player request: HTTP %d (error %d, %s, %d ms)",
                    matched_video.c_str(), player_status, player_error,
                    player_stage.empty() ? "ok" : player_stage.c_str(),
                    player_elapsed_ms);
    } else {
      std::snprintf(detail, sizeof(detail),
                    "artist search: HTTP %d (error %d, %s, %d ms), %zu candidate(s); "
                    "title-only search: %s HTTP %d (error %d, %s, %d ms), "
                    "%zu candidate(s)",
                    first_answer.status, first_answer.error,
                    first_answer.stage.empty() ? "no stage" : first_answer.stage.c_str(),
                    first_answer.elapsed_ms, first_answer.count,
                    title_search_ran ? "" : "not run,", title_answer.status,
                    title_answer.error,
                    title_answer.stage.empty() ? "no stage" : title_answer.stage.c_str(),
                    title_answer.elapsed_ms, title_answer.count);
    }
    last_error_ = detail;
  }

  if (cache_.size() >= kMaxCache) {
    auto oldest = cache_.begin();
    for (auto it = cache_.begin(); it != cache_.end(); ++it) {
      if (it->first != key && it->second.last_used < oldest->second.last_used)
        oldest = it;
    }
    if (oldest != cache_.end() && oldest->first != key)
      cache_.erase(oldest);
  }
  cache_[key] = {outcome, next_retry_ms(now, conclusive), tick_};
  return outcome;
}

} // namespace prn
