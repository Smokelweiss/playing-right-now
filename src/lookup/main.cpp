/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Lookup helper: runs the YouTube music lookup for the OBS plugin in its own
 * process.
 *
 * A VPN split tunnel can keep obs64.exe off the tunnel by image path, which
 * leaves OBS without the DNS and route the browser uses; a child process has
 * its own path and is not excluded, so the plugin delegates the request here.
 *
 * stdin : title\nartist\n   (UTF-8, one field per line), or
 *         identify\npage title\nartist\nlength_ms\n   when the plugin asks
 *         which video a browser window names.
 * stdout: music|not-music|unknown, then an optional diagnostic line, then an
 *         optional `transport` marker when the network itself failed; an
 *         identify request is answered with identified + title, mismatched or
 *         unidentified instead.
 */
#include "core/lookup_process.hpp"
#include "core/youtube_music.hpp"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

std::string read_line()
{
  std::string line;
  if (!std::getline(std::cin, line))
    return {};
  if (!line.empty() && line.back() == '\r')
    line.pop_back();
  return line;
}

const char *verdict_text(prn::LookupOutcome outcome)
{
  switch (outcome) {
  case prn::LookupOutcome::Music:
    return "music";
  case prn::LookupOutcome::NotMusic:
    return "not-music";
  case prn::LookupOutcome::Unknown:
    break;
  }
  return "unknown";
}

} // namespace

int main()
{
  // Never spawn another helper from inside the helper.
  prn::set_external_lookup_allowed(false);

  const std::string first = read_line();
  if (first.empty())
    return 2;

  if (first == "identify") {
    // Window-title mode: the plugin cannot tell which tab is playing, so it
    // sends the caption and the length the media session reports.
    const std::string page_title = read_line();
    const std::string artist = read_line();
    const int64_t duration_ms =
        std::strtoll(read_line().c_str(), nullptr, 10);
    if (page_title.empty() || duration_ms <= 0)
      return 2;

    prn::YoutubeMusicLookup lookup;
    std::string resolved;
    const prn::IdentifyVerdict verdict =
        lookup.identify_video(page_title, artist, duration_ms, resolved);
    switch (verdict) {
    case prn::IdentifyVerdict::Matched:
      std::printf("identified\n%s\n", resolved.c_str());
      break;
    case prn::IdentifyVerdict::Mismatched:
      std::printf("mismatched\n");
      break;
    case prn::IdentifyVerdict::Unknown:
      std::printf("unidentified\n");
      break;
    }
    if (!lookup.last_error().empty())
      std::printf("%s\n", lookup.last_error().c_str());
    if (verdict == prn::IdentifyVerdict::Unknown && lookup.last_unknown_was_transport())
      std::printf("transport\n");
    return 0;
  }

  const std::string title = first;
  const std::string artist = read_line();

  prn::YoutubeMusicLookup lookup;
  const prn::LookupOutcome outcome = lookup.lookup_music(title, artist);
  std::printf("%s\n", verdict_text(outcome));
  if (!lookup.last_error().empty())
    std::printf("%s\n", lookup.last_error().c_str());
  if (outcome == prn::LookupOutcome::Unknown && lookup.last_unknown_was_transport())
    std::printf("transport\n");
  return 0;
}
