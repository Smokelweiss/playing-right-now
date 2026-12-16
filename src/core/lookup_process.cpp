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
  std::string lines[3];
  int found = 0;
  std::size_t pos = 0;
  while (found < 3 && pos <= text.size()) {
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
  out.transport_failure = false;
  // The transport marker is the last line only when the helper had a
  // diagnostic to print; a bare `unknown\ntransport` is accepted too.
  if (found > 1 && lines[1] == "transport") {
    out.transport_failure = true;
    return true;
  }
  if (found > 1)
    out.error = lines[1];
  if (found > 2 && lines[2] == "transport")
    out.transport_failure = true;
  return true;
}

bool parse_identify_answer(const std::string &text, ExternalIdentify &out)
{
  std::string lines[4];
  int found = 0;
  std::size_t pos = 0;
  while (found < 4 && pos <= text.size()) {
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

  out.verdict = IdentifyVerdict::Unknown;
  out.title.clear();
  out.error.clear();
  out.transport_failure = false;
  if (found == 0)
    return false;

  const std::string &verdict = lines[0];
  if (verdict == "identified") {
    // `identified` without a title line is no answer; the caller falls back.
    if (found < 2 || lines[1].empty())
      return false;
    out.verdict = IdentifyVerdict::Matched;
    out.title = lines[1];
    if (found > 2)
      out.error = lines[2];
    if (found > 3 && lines[3] == "transport")
      out.transport_failure = true;
    return true;
  }
  if (verdict == "mismatched") {
    out.verdict = IdentifyVerdict::Mismatched;
    if (found > 1)
      out.error = lines[1];
    if (found > 2 && lines[2] == "transport")
      out.transport_failure = true;
    return true;
  }
  if (verdict == "unidentified") {
    if (found > 1)
      out.error = lines[1];
    if (found > 2 && lines[2] == "transport")
      out.transport_failure = true;
    return true;
  }
  return false;
}

} // namespace prn
