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
// A renderer block is roughly 30 KiB in the pretty-printed response. Niche
// uploads often sit deep in the first page, so the cap covers a full answer
// (~1 MiB observed) instead of cutting the list at the first 15 results.
constexpr std::size_t kSearchCap = 2u * 1024u * 1024u;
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

// Base letter for a Latin letter that carries a diacritic. Uploaders and
// players rarely agree on them: SMTC reports "Kensho", YouTube publishes
// "Kenshō", and a byte comparison would hide a real album. Only the Latin
// blocks are folded; other scripts stay byte-exact (and are still compared,
// just not transliterated).
const char *latin_base_letter(unsigned cp)
{
  switch (cp) {
  case 0x00C0: case 0x00C1: case 0x00C2: case 0x00C3: case 0x00C4: case 0x00C5:
  case 0x00E0: case 0x00E1: case 0x00E2: case 0x00E3: case 0x00E4: case 0x00E5:
  case 0x0100: case 0x0101: case 0x0102: case 0x0103: case 0x0104: case 0x0105:
    return "a";
  case 0x00C6: case 0x00E6:
    return "ae";
  case 0x00C7: case 0x00E7: case 0x0106: case 0x0107: case 0x0108: case 0x0109:
  case 0x010A: case 0x010B: case 0x010C: case 0x010D:
    return "c";
  case 0x00D0: case 0x00F0: case 0x010E: case 0x010F: case 0x0110: case 0x0111:
    return "d";
  case 0x00C8: case 0x00C9: case 0x00CA: case 0x00CB: case 0x00E8: case 0x00E9:
  case 0x00EA: case 0x00EB: case 0x0112: case 0x0113: case 0x0114: case 0x0115:
  case 0x0116: case 0x0117: case 0x0118: case 0x0119: case 0x011A: case 0x011B:
    return "e";
  case 0x011C: case 0x011D: case 0x011E: case 0x011F: case 0x0120: case 0x0121:
  case 0x0122: case 0x0123:
    return "g";
  case 0x0124: case 0x0125: case 0x0126: case 0x0127:
    return "h";
  case 0x00CC: case 0x00CD: case 0x00CE: case 0x00CF: case 0x00EC: case 0x00ED:
  case 0x00EE: case 0x00EF: case 0x0128: case 0x0129: case 0x012A: case 0x012B:
  case 0x012C: case 0x012D: case 0x012E: case 0x012F: case 0x0130: case 0x0131:
    return "i";
  case 0x0134: case 0x0135:
    return "j";
  case 0x0136: case 0x0137: case 0x0138:
    return "k";
  case 0x0139: case 0x013A: case 0x013B: case 0x013C: case 0x013D: case 0x013E:
  case 0x0141: case 0x0142:
    return "l";
  case 0x00D1: case 0x00F1: case 0x0143: case 0x0144: case 0x0145: case 0x0146:
  case 0x0147: case 0x0148: case 0x014A: case 0x014B:
    return "n";
  case 0x00D2: case 0x00D3: case 0x00D4: case 0x00D5: case 0x00D6: case 0x00F2:
  case 0x00F3: case 0x00F4: case 0x00F5: case 0x00F6: case 0x014C: case 0x014D:
  case 0x014E: case 0x014F: case 0x0150: case 0x0151:
    return "o";
  case 0x0152: case 0x0153:
    return "oe";
  case 0x0154: case 0x0155: case 0x0156: case 0x0157: case 0x0158: case 0x0159:
    return "r";
  case 0x015A: case 0x015B: case 0x015C: case 0x015D: case 0x015E: case 0x015F:
  case 0x0160: case 0x0161: case 0x017F:
    return "s";
  case 0x0162: case 0x0163: case 0x0164: case 0x0165: case 0x0166: case 0x0167:
    return "t";
  case 0x00DE: case 0x00FE:
    return "th";
  case 0x00D9: case 0x00DA: case 0x00DB: case 0x00DC: case 0x00F9: case 0x00FA:
  case 0x00FB: case 0x00FC: case 0x0168: case 0x0169: case 0x016A: case 0x016B:
  case 0x016C: case 0x016D: case 0x016E: case 0x016F: case 0x0170: case 0x0171:
  case 0x0172: case 0x0173:
    return "u";
  case 0x0174: case 0x0175:
    return "w";
  case 0x00DD: case 0x00FD: case 0x00FF: case 0x0176: case 0x0177: case 0x0178:
    return "y";
  case 0x0179: case 0x017A: case 0x017B: case 0x017C: case 0x017D: case 0x017E:
    return "z";
  default:
    return nullptr;
  }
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
    // Latin letters with diacritics fold to their base letter, so "Kenshō"
    // and "Kensho" compare equal. Only two-byte sequences are folded.
    if ((c == 0xC3 || c == 0xC4 || c == 0xC5) && i + 1 < text.size()) {
      const unsigned char next = static_cast<unsigned char>(text[i + 1]);
      const unsigned cp = ((c & 0x1Fu) << 6) | (next & 0x3Fu);
      if (const char *folded = latin_base_letter(cp)) {
        if (pending_space && !out.empty())
          out += ' ';
        pending_space = false;
        out += folded;
        ++i;
        continue;
      }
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


int64_t parse_length_ms(const std::string &text)
{
  if (text.empty() || text.size() > 12)
    return 0;
  int64_t total = 0;
  int parts = 0;
  std::size_t pos = 0;
  while (true) {
    const std::size_t colon = text.find(':', pos);
    const std::size_t stop = colon == std::string::npos ? text.size() : colon;
    if (stop == pos || stop - pos > 6)
      return 0;
    int64_t value = 0;
    for (std::size_t i = pos; i < stop; ++i) {
      const char c = text[i];
      if (c < '0' || c > '9')
        return 0;
      value = value * 10 + (c - '0');
    }
    // "4:13", "05:43" or "1:22:05": at most hours, minutes and seconds, and
    // each step folds the previous value into minutes.
    if (parts >= 3)
      return 0;
    total = total * 60 + value;
    ++parts;
    if (colon == std::string::npos)
      break;
    pos = colon + 1;
  }
  return total * 1000;
}


std::vector<YoutubeCandidate> parse_search_results(const std::string &json)
{
  static const std::regex kVideoId(R"re("videoId"\s*:\s*"([^"]+)")re");
  static const std::regex kTitle(
      R"re("title"\s*:\s*\{\s*"runs"\s*:\s*\[\s*\{\s*"text"\s*:\s*"((?:[^"\\]|\\.)*)")re");
  static const std::regex kChannel(
      R"re("(?:longBylineText|ownerText|shortBylineText)"\s*:\s*\{\s*"runs"\s*:\s*\[\s*\{\s*"text"\s*:\s*"((?:[^"\\]|\\.)*)")re");
  static const std::regex kMusicBadge(R"re("iconType"\s*:\s*"MUSIC")re");
  // The clip length sits in the thumbnail overlay, after the video id and the
  // title: `"lengthText":{"accessibility":{.."label":"4:13"},"simpleText":"4:13"}`.
  static const std::regex kLengthText(R"re("([0-9]+(?::[0-9]+)+)")re");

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
    const std::size_t length_at = block.find("\"lengthText\"");
    if (length_at != std::string::npos) {
      const std::size_t stop = std::min(block.size(), length_at + 400);
      item.length_ms =
          parse_length_ms(first_capture(block.substr(length_at, stop - length_at), kLengthText));
    }
    if (!item.video_id.empty())
      out.push_back(std::move(item));
  }
  return out;
}

namespace {

std::vector<std::string> split_words(const std::string &normalized)
{
  std::vector<std::string> words;
  std::size_t pos = 0;
  while (pos < normalized.size()) {
    const std::size_t space = normalized.find(' ', pos);
    const std::size_t end = space == std::string::npos ? normalized.size() : space;
    if (end > pos)
      words.push_back(normalized.substr(pos, end - pos));
    if (space == std::string::npos)
      break;
    pos = space + 1;
  }
  return words;
}

bool same_channel(const std::string &performer, const std::string &channel)
{
  if (performer.empty() || channel.empty())
    return false;
  const std::string name = normalize_title(channel);
  return name == performer || name.find(performer) != std::string::npos ||
         performer.find(name) != std::string::npos;
}

} // namespace

const YoutubeCandidate *best_search_match(const std::vector<YoutubeCandidate> &items,
                                          const std::string &title,
                                          const std::string &artist)
{
  const std::string playing = normalize_title(title);
  const std::string performer = normalize_title(artist);
  const auto playing_words = split_words(playing);
  const YoutubeCandidate *best = nullptr;
  int best_score = -1;

  for (const auto &item : items) {
    if (item.video_id.empty())
      continue;

    const std::string candidate = normalize_title(item.title);
    if (candidate.empty() || playing.empty())
      continue;

    // An exact title is the strongest signal. A contained title is accepted
    // only when it is a substantial part of the other title (e.g. "Song
    // (Official Video)" contains "Song"), never a one-word fragment that
    // happens to occur inside a long unrelated title: a two-word ambient title
    // must not claim the first result that merely starts with those words.
    int score = 0;
    if (candidate == playing) {
      score += 5;
    } else if (candidate.find(playing) != std::string::npos &&
               (playing_words.size() * 2 >= split_words(candidate).size() ||
                same_channel(performer, item.channel))) {
      score += 3;
    } else if (playing.find(candidate) != std::string::npos &&
               candidate.size() * 2 >= playing.size()) {
      score += 2;
    } else {
      continue;
    }

    if (same_channel(performer, item.channel))
      score += 4;
    if (score > best_score) {
      best = &item;
      best_score = score;
    }
  }
  if (best)
    return best;

  // Search answers for niche uploads often carry a slightly different title:
  // the page says "(full EP, 2021)" where the upload says "(Album, 2021)", or
  // the track list gained an "I &". Nothing compares equal, yet the release is
  // in the list. A long, distinctive title may then match on shared words.
  // The policy stays conservative: at least four playing words, the first two
  // words identical, at least 70% of the words shared and no more than three
  // words of length difference. The player response still decides whether the
  // matched video is music, so a random unrelated music video is the worst
  // outcome, not a random video.
  if (playing_words.size() < 4)
    return nullptr;

  int fuzzy_score = -1;
  for (const auto &item : items) {
    if (item.video_id.empty())
      continue;
    const auto words = split_words(normalize_title(item.title));
    if (words.size() < 4)
      continue;
    if (words.size() + 3 < playing_words.size() ||
        playing_words.size() + 3 < words.size())
      continue;
    if (words[0] != playing_words[0] || words[1] != playing_words[1])
      continue;

    std::size_t shared = 0;
    for (const auto &word : playing_words)
      if (std::find(words.begin(), words.end(), word) != words.end())
        ++shared;
    if (shared * 10 < playing_words.size() * 7)
      continue;

    int score = static_cast<int>(shared) * 2;
    // A matching four-digit word is almost always the release year and tells
    // two same-named uploads apart.
    bool year_match = false;
    for (const auto &word : words) {
      if (word.size() == 4 &&
          std::all_of(word.begin(), word.end(),
                      [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }) &&
          std::find(playing_words.begin(), playing_words.end(), word) != playing_words.end())
        year_match = true;
    }
    if (year_match)
      ++score;
    if (same_channel(performer, item.channel))
      score += 2;

    if (score > fuzzy_score) {
      fuzzy_score = score;
      best = &item;
    }
  }
  return best;
}

PageIdentity identify_page_candidate(const std::vector<YoutubeCandidate> &items,
                                     const std::string &page_title,
                                     const std::string &artist, int64_t duration_ms)
{
  // Search results print the length in whole seconds, and the media session
  // rounds its own value, so only a gap wider than a couple of seconds proves a
  // different video.
  constexpr int64_t kToleranceMs = 2000;

  PageIdentity out;
  if (page_title.empty() || duration_ms <= 0)
    return out;

  std::vector<YoutubeCandidate> same_length;
  same_length.reserve(items.size());
  for (const auto &item : items) {
    if (item.video_id.empty() || item.length_ms <= 0)
      continue;
    const int64_t gap = item.length_ms > duration_ms ? item.length_ms - duration_ms
                                                    : duration_ms - item.length_ms;
    if (gap <= kToleranceMs)
      same_length.push_back(item);
  }
  if (const YoutubeCandidate *match = best_search_match(same_length, page_title, artist)) {
    out.verdict = IdentifyVerdict::Matched;
    out.resolved_title = match->title;
    return out;
  }

  // Nothing of the right length: when the page title itself is in the answer
  // with another length, the window names a video the session is not playing.
  const YoutubeCandidate *titled = best_search_match(items, page_title, artist);
  if (titled && titled->length_ms > 0) {
    const int64_t gap = titled->length_ms > duration_ms
                            ? titled->length_ms - duration_ms
                            : duration_ms - titled->length_ms;
    if (gap > kToleranceMs)
      out.verdict = IdentifyVerdict::Mismatched;
  }
  return out;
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

// How long a "no confident answer" is remembered. The request itself worked,
// so retrying is cheap, but the same title must not hit the network on every
// poll while a long video plays.
constexpr int64_t kInconclusiveRetryMs = 30000;

int64_t YoutubeMusicLookup::next_retry_ms(int64_t now, bool conclusive,
                                          bool transport_failure)
{
  if (conclusive) {
    consecutive_failures_ = 0;
    suspended_until_ms_ = 0;
    return 0;
  }
  if (!transport_failure) {
    // YouTube answered; it simply did not agree that the title matches. That
    // says nothing about the next track, so it must not trip the breaker:
    // three obscure non-music videos in a row used to hide every later song
    // for minutes.
    consecutive_failures_ = 0;
    suspended_until_ms_ = 0;
    return now + kInconclusiveRetryMs;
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
    if (cached->second.retry_after_ms == 0 || now < cached->second.retry_after_ms) {
      last_error_ = cached->second.error;
      last_unknown_transport_ =
          cached->second.outcome == LookupOutcome::Unknown && cached->second.transport;
      return cached->second.outcome;
    }
  }

  LookupOutcome outcome = LookupOutcome::Unknown;
  bool conclusive = false;
  bool transport_failure = false;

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
    last_error_ = "lookups paused after repeated network failures";
    last_unknown_transport_ = true;
    cache_[key] = {LookupOutcome::Unknown, suspended_until_ms_, tick_, last_error_, true};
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
    transport_failure = outcome == LookupOutcome::Unknown && external.transport_failure;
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
      if (!answer_out.ok) {
        transport_failure = true;
        return std::vector<YoutubeCandidate>{};
      }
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

        if (!player.ok())
          transport_failure = true;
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
    if (!external_error.empty()) {
      last_error_ = external_error;
    } else if (had_match) {
      char detail[512];
      std::snprintf(detail, sizeof(detail),
                    "matched %s, player request: HTTP %d (error %d, %s, %d ms)",
                    matched_video.c_str(), player_status, player_error,
                    player_stage.empty() ? "ok" : player_stage.c_str(),
                    player_elapsed_ms);
      last_error_ = detail;
    } else {
      char detail[512];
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
      last_error_ = detail;
    }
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
  last_unknown_transport_ = outcome == LookupOutcome::Unknown && transport_failure;
  cache_[key] = {outcome, next_retry_ms(now, conclusive, transport_failure), tick_,
                 last_error_, transport_failure};
  return outcome;
}

IdentifyVerdict YoutubeMusicLookup::identify_video(const std::string &page_title,
                                                   const std::string &artist,
                                                   int64_t duration_ms,
                                                   std::string &title_out,
                                                   const std::atomic<bool> *cancel)
{
  title_out.clear();
  const std::string normalized = normalize_title(page_title);
  if (normalized.empty() || duration_ms <= 0)
    return IdentifyVerdict::Unknown;

  const std::string key = normalized + '\x1f' + std::to_string(duration_ms / 1000);
  const int64_t now = now_ms();
  ++tick_;

  const auto cached = title_cache_.find(key);
  if (cached != title_cache_.end()) {
    cached->second.last_used = tick_;
    if (cached->second.retry_after_ms == 0 || now < cached->second.retry_after_ms) {
      title_out = cached->second.title;
      return cached->second.verdict;
    }
  }

  IdentifyVerdict verdict = IdentifyVerdict::Unknown;
  bool transport_failure = false;
  bool helper_ran = false;
  std::string helper_error;
  int last_status = 0;
  int last_error_code = 0;
  int last_count = 0;
  std::string last_stage;
  bool searched = false;

  if (!kLookupSupported) {
    // No TLS client: the caller keeps the session title, as documented.
  } else if (now < suspended_until_ms_) {
    title_cache_[key] = {IdentifyVerdict::Unknown, {}, suspended_until_ms_, tick_};
    return IdentifyVerdict::Unknown;
  } else {
    ExternalIdentify external;
    helper_ran =
        external_lookup_enabled() &&
        run_external_identify(page_title, artist, duration_ms, cancel, external);
    if (helper_ran) {
      verdict = external.verdict;
      title_out = external.title;
      helper_error = external.error;
      transport_failure = verdict == IdentifyVerdict::Unknown && external.transport_failure;
      searched = true;
    } else if (cancel && cancel->load()) {
      return IdentifyVerdict::Unknown;
    } else {
      // The helper is missing or older: ask YouTube from inside OBS. The
      // artist-qualified query ranks the channel's upload first; a title-only
      // query is the fallback when that answer carried no usable candidate.
      auto search = [&](const std::string &query) {
        std::string search_body =
            R"({"context":{"client":{"clientName":"WEB","clientVersion":"2.20241201.00.00","hl":"en","gl":"US"}},"query":")";
        search_body += jsonlite::escape(query);
        search_body += R"(","params":"EgIQAQ%3D%3D"})";

        const HttpResult answer =
            http_post_json(kSearchUrl, search_body, kTimeoutMs, kSearchCap, cancel);
        searched = true;
        last_status = answer.status;
        last_error_code = answer.error_code;
        last_stage = answer.stage;
        if (!answer.ok()) {
          transport_failure = true;
          return std::vector<YoutubeCandidate>{};
        }
        auto found = parse_search_results(answer.body);
        last_count = static_cast<int>(found.size());
        return found;
      };

      std::vector<YoutubeCandidate> items =
          search(artist.empty() ? page_title : artist + " " + page_title);
      if (cancel && cancel->load())
        return IdentifyVerdict::Unknown;
      PageIdentity identity =
          identify_page_candidate(items, page_title, artist, duration_ms);
      if (identity.verdict == IdentifyVerdict::Unknown && !artist.empty() && !transport_failure) {
        items = search(page_title);
        if (cancel && cancel->load())
          return IdentifyVerdict::Unknown;
        identity = identify_page_candidate(items, page_title, artist, duration_ms);
      }
      verdict = identity.verdict;
      title_out = identity.resolved_title;
    }
  }

  int64_t retry_after = 0;
  if (verdict == IdentifyVerdict::Matched) {
    // A video keeps its title, so the answer stays valid for the session.
    consecutive_failures_ = 0;
    suspended_until_ms_ = 0;
    retry_after = 0;
    last_error_.clear();
  } else if (verdict == IdentifyVerdict::Mismatched) {
    // YouTube answered; the window simply names another video. Not a network
    // problem, so the breaker stays closed.
    consecutive_failures_ = 0;
    suspended_until_ms_ = 0;
    retry_after = now + kInconclusiveRetryMs;
    last_error_.clear();
  } else {
    retry_after = transport_failure ? next_retry_ms(now, false, true)
                                    : now + kInconclusiveRetryMs;
    if (!helper_error.empty()) {
      last_error_ = "helper: " + helper_error;
    } else {
      char detail[256];
      std::snprintf(detail, sizeof(detail),
                    "window title search: HTTP %d (error %d, %s), %d candidate(s)%s",
                    last_status, last_error_code,
                    last_stage.empty() ? "ok" : last_stage.c_str(), last_count,
                    searched ? "" : ", helper not installed");
      last_error_ = detail;
    }
  }

  if (title_cache_.size() >= kMaxCache) {
    auto oldest = title_cache_.begin();
    for (auto it = title_cache_.begin(); it != title_cache_.end(); ++it) {
      if (it->first != key && it->second.last_used < oldest->second.last_used)
        oldest = it;
    }
    if (oldest != title_cache_.end() && oldest->first != key)
      title_cache_.erase(oldest);
  }
  title_cache_[key] = {verdict, title_out, retry_after, tick_};
  last_unknown_transport_ = verdict == IdentifyVerdict::Unknown && transport_failure;
  return verdict;
}

} // namespace prn
