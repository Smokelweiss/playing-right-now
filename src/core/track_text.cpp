/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/track_text.hpp"

#include "core/youtube_music.hpp"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <vector>

namespace prn {

namespace {

std::string trim(const std::string &text)
{
  std::size_t begin = 0;
  while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])))
    ++begin;
  std::size_t end = text.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
    --end;
  return text.substr(begin, end - begin);
}

// Byte length of a dash-like separator at `pos`, or 0 when there is none.
// The typographic dashes are UTF-8 sequences, so they cannot be read as one
// char; "-", ":", "|" are plain ASCII.
std::size_t separator_length(const std::string &text, std::size_t pos)
{
  if (pos >= text.size())
    return 0;
  const char c = text[pos];
  if (c == '-' || c == ':' || c == '|')
    return 1;
  if (c == '~')
    return 1;
  if (pos + 2 < text.size() && static_cast<unsigned char>(text[pos]) == 0xE2 &&
      static_cast<unsigned char>(text[pos + 1]) == 0x80 &&
      (static_cast<unsigned char>(text[pos + 2]) == 0x93 ||
       static_cast<unsigned char>(text[pos + 2]) == 0x94))
    return 3; // en dash / em dash
  return 0;
}

std::vector<std::string> words_of(const std::string &normalized)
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

// Words that describe the release rather than the song. Both sides of a
// variant carry a different subset of these, so they must not decide equality.
bool is_release_word(const std::string &word)
{
  static const std::vector<std::string> kWords = {
      "official",  "video",    "music",   "audio",   "lyric",    "lyrics",
      "remaster",  "remastered", "hd",    "hq",      "uhd",      "4k",
      "8k",        "1080p",    "720p",    "visualizer", "visualiser", "mv",
      "explicit",  "clean",    "radio",   "edit",    "version",  "album",
      "single",    "ep",       "full",    "deluxe",  "anniversary", "bonus",
      "track",     "premiere", "premieres"};
  for (const auto &candidate : kWords)
    if (word == candidate)
      return true;
  return false;
}

bool is_year(const std::string &word)
{
  if (word.size() != 4)
    return false;
  return std::all_of(word.begin(), word.end(), [](char c) {
    return std::isdigit(static_cast<unsigned char>(c)) != 0;
  });
}

std::vector<std::string> core_words(const std::string &title)
{
  // One-letter words are kept on purpose: "Part 1" and "Part 2" differ only in
  // them, and dropping them would merge two different tracks.
  std::vector<std::string> words = words_of(normalize_title(title));
  words.erase(std::remove_if(words.begin(), words.end(),
                             [](const std::string &word) {
                               return is_release_word(word) || is_year(word);
                             }),
              words.end());
  return words;
}

} // namespace

std::string strip_artist_prefix(const std::string &title, const std::string &artist)
{
  if (title.empty() || artist.empty())
    return title;

  const auto artist_words = words_of(normalize_title(artist));
  if (artist_words.empty())
    return title;

  // Walk the raw title word by word so the original spelling of the remaining
  // title is kept; only the prefix is dropped.
  std::size_t pos = 0;
  std::size_t artist_index = 0;
  // "Rick Astley: Keep Singing" ends the last artist word with the separator
  // itself, so remember that the separator was already consumed.
  bool separator_consumed = false;
  while (artist_index < artist_words.size()) {
    while (pos < title.size() && std::isspace(static_cast<unsigned char>(title[pos])))
      ++pos;
    const std::size_t word_start = pos;
    while (pos < title.size() && !std::isspace(static_cast<unsigned char>(title[pos])))
      ++pos;
    if (pos <= word_start)
      return title;
    const std::vector<std::string> word_norm =
        words_of(normalize_title(title.substr(word_start, pos - word_start)));
    if (word_norm.empty() || word_norm.size() > artist_words.size() - artist_index) {
      // The artist can be glued to the rest with an unspaced dash
      // ("Rick Astley—Never Gonna Give You Up"): the raw word then carries
      // more words than the artist has left. Split at the first separator whose
      // left side is exactly the remaining artist.
      std::size_t cut = std::string::npos;
      for (std::size_t at = word_start + 1; at < pos;) {
        const std::size_t sep = separator_length(title, at);
        if (sep == 0) {
          ++at;
          continue;
        }
        const auto prefix =
            words_of(normalize_title(title.substr(word_start, at - word_start)));
        if (!prefix.empty() && artist_index + prefix.size() == artist_words.size() &&
            std::equal(prefix.begin(), prefix.end(), artist_words.begin() + artist_index)) {
          cut = at;
          break;
        }
        at += sep;
      }
      if (cut == std::string::npos)
        return title;
      pos = cut + separator_length(title, cut);
      separator_consumed = true;
      artist_index = artist_words.size();
      break;
    }
    // One raw word can normalise to several ("Jay-Z" -> "jay z"), so match a
    // slice of the artist, not one word.
    for (std::size_t offset = 0; offset < word_norm.size(); ++offset)
      if (word_norm[offset] != artist_words[artist_index + offset])
        return title;
    const char last = title[pos - 1];
    if (last == ':' || last == '|' || last == '~' || last == '-')
      separator_consumed = true;
    artist_index += word_norm.size();
  }

  std::size_t rest = pos;
  while (rest < title.size() && std::isspace(static_cast<unsigned char>(title[rest])))
    ++rest;
  if (!separator_consumed) {
    const std::size_t dash = separator_length(title, rest);
    if (dash == 0)
      return title;
    rest += dash;
    separator_consumed = true;
  }
  while (rest < title.size() && std::isspace(static_cast<unsigned char>(title[rest])))
    ++rest;

  const std::string remaining = trim(title.substr(rest));
  return remaining.empty() ? title : remaining;
}

bool same_track_variant(const std::string &title_a, const std::string &title_b)
{
  const auto words_a = core_words(title_a);
  const auto words_b = core_words(title_b);
  if (words_a.empty() || words_b.empty())
    return false;

  // Only release words and their order may differ ("… (Official Video) (4K
  // Remaster)" vs "… (Official Music Video)"). Anything else — a different
  // word, an added number, a missing one — is treated as another track: a
  // false "same song" keeps the old title (and the old lookup) on screen
  // indefinitely, which is far worse than one extra lookup.
  return std::is_permutation(words_a.begin(), words_a.end(), words_b.begin(), words_b.end());
}

} // namespace prn
