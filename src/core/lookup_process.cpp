/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/lookup_process.hpp"

namespace prn {
namespace {

std::atomic<bool> g_external_allowed{true};

} // namespace

void set_external_lookup_allowed(bool allowed)
{
  g_external_allowed.store(allowed);
}

bool external_lookup_enabled()
{
  return g_external_allowed.load();
}

bool parse_helper_answer(const std::string &text, ExternalLookup &out)
{
  std::string lines[2];
  int found = 0;
  std::size_t pos = 0;
  while (found < 2 && pos <= text.size()) {
    const std::size_t end = text.find('\n', pos);
    std::string line =
        text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    lines[found++] = std::move(line);
    if (end == std::string::npos)
      break;
    pos = end + 1;
  }

  const std::string &verdict = lines[0];
  if (verdict == "music")
    out.outcome = LookupOutcome::Music;
  else if (verdict == "not-music")
    out.outcome = LookupOutcome::NotMusic;
  else if (verdict == "unknown")
    out.outcome = LookupOutcome::Unknown;
  else
    return false;

  out.error.clear();
  if (found > 1)
    out.error = lines[1];
  return true;
}

} // namespace prn
