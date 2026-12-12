/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/music_filter.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

namespace prn {

namespace {

std::string lower_ascii(std::string value)
{
  for (char &c : value)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}

bool contains(const std::string &text, const char *needle)
{
  return text.find(needle) != std::string::npos;
}

// Browsers publish SMTC sessions for every tab that plays audio, including
// ordinary videos. No other app class needs the heuristic.
bool is_browser(const std::string &app)
{
  return contains(app, "chrome") || contains(app, "chromium") ||
         contains(app, "msedge") || contains(app, "edge") ||
         contains(app, "firefox") || contains(app, "opera") ||
         contains(app, "brave") || contains(app, "vivaldi") ||
         contains(app, "safari");
}

// The extension host stores the page hostname in `appId`; it looks like
// "music.youtube.com" (no scheme, no path).
std::string page_host(const NowPlayingState &state)
{
  if (state.kind != SourceKind::Extension)
    return {};
  std::string host = lower_ascii(state.app_id);
  const size_t cut = host.find_first_of("/:?#");
  if (cut != std::string::npos)
    host.resize(cut);
  while (!host.empty() && host.back() == '.')
    host.pop_back();
  if (host.rfind("www.", 0) == 0)
    host.erase(0, 4);
  return host;
}

bool host_is(const std::string &host, const char *domain)
{
  if (host == domain)
    return true;
  const size_t len = std::strlen(domain);
  return host.size() > len && host.compare(host.size() - len, len, domain) == 0 &&
         host[host.size() - len - 1] == '.';
}

bool music_host(const std::string &host)
{
  return host_is(host, "music.youtube.com") || host_is(host, "open.spotify.com") ||
         host_is(host, "soundcloud.com") || host_is(host, "music.apple.com") ||
         host_is(host, "deezer.com") || host_is(host, "tidal.com") ||
         host_is(host, "bandcamp.com") || host_is(host, "music.amazon.com") ||
         host_is(host, "music.yandex.ru") || host_is(host, "music.yandex.com") ||
         host_is(host, "audius.co") || host_is(host, "mixcloud.com");
}

bool video_host(const std::string &host)
{
  return host_is(host, "youtube.com") || host_is(host, "youtu.be") ||
         host_is(host, "twitch.tv") || host_is(host, "vimeo.com") ||
         host_is(host, "dailymotion.com") || host_is(host, "rutube.ru") ||
         host_is(host, "kick.com");
}

} // namespace

bool looks_like_music(const NowPlayingState &state)
{
  const std::string app =
      lower_ascii(state.app_name + " " + state.app_id + " " + state.source_id);
  if (!is_browser(app))
    return true; // Spotify, VLC, foobar2000 and friends are music players.

  const std::string host = page_host(state);
  if (!host.empty()) {
    if (music_host(host))
      return true;
    if (video_host(host))
      return false;
    // A random web page that happens to play audio is not evidence of music.
    return false;
  }

  // Browser session without a URL: album metadata separates music services
  // (Spotify Web, YouTube Music) from ordinary YouTube videos, which only
  // publish a title and a channel name.
  return !state.album.empty();
}

} // namespace prn
