/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/filter.hpp"

#include <cctype>
#include <vector>

namespace prn {

namespace {

std::string lower_ascii(std::string value)
{
  for (char &c : value)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}

bool wildcard_match(const std::string &pattern, const std::string &text)
{
  size_t p = 0;
  size_t t = 0;
  size_t star = std::string::npos;
  size_t mark = 0;

  while (t < text.size()) {
    if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
      ++p;
      ++t;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      mark = t;
    } else if (star != std::string::npos) {
      p = star + 1;
      t = ++mark;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*')
    ++p;
  return p == pattern.size();
}

// A pattern without wildcards ("vlc") matches anywhere in the field, so that
// "vlc" finds "vlc.exe" and "smtc:vlc.exe". Patterns with wildcards match the
// whole field ("vlc.*" or "smtc:*").
bool pattern_matches(const std::string &pattern, const std::string &text)
{
  if (pattern.find('*') != std::string::npos || pattern.find('?') != std::string::npos)
    return wildcard_match(pattern, text);
  return text.find(pattern) != std::string::npos;
}

std::vector<std::string> split_patterns(const std::string &filter)
{
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= filter.size()) {
    size_t comma = filter.find(',', start);
    if (comma == std::string::npos)
      comma = filter.size();
    std::string item = filter.substr(start, comma - start);
    const size_t first = item.find_first_not_of(" \t\r\n");
    const size_t last = item.find_last_not_of(" \t\r\n");
    if (first != std::string::npos)
      out.push_back(item.substr(first, last - first + 1));
    start = comma + 1;
  }
  return out;
}

} // namespace

bool source_matches(const NowPlayingState &state, const std::string &filter)
{
  const auto patterns = split_patterns(filter);
  if (patterns.empty())
    return true;

  const std::string source_id = lower_ascii(state.source_id);
  const std::string app_id = lower_ascii(state.app_id);
  const std::string app_name = lower_ascii(state.app_name);

  for (const auto &raw : patterns) {
    const std::string pattern = lower_ascii(raw);
    if (pattern_matches(pattern, source_id) || pattern_matches(pattern, app_id) ||
        pattern_matches(pattern, app_name))
      return true;
  }
  return false;
}

} // namespace prn
