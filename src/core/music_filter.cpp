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

// The extension host stores the page hostname in `web_host` (and in `appId`
// when the session came straight from the extension); it looks like
// "music.youtube.com" (no scheme, no path).
std::string page_host(const NowPlayingState &state)
{
  std::string host = state.web_host;
  if (host.empty() && state.kind == SourceKind::Extension)
    host = state.app_id;
  host = lower_ascii(std::move(host));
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

std::string page_category(const NowPlayingState &state)
{
  std::string category = lower_ascii(state.genre);
  const size_t first = category.find_first_not_of(" \t");
  if (first == std::string::npos)
    return {};
  const size_t last = category.find_last_not_of(" \t");
  return category.substr(first, last - first + 1);
}

} // namespace

bool looks_like_music(const NowPlayingState &state)
{
  const std::string app =
      lower_ascii(state.app_name + " " + state.app_id + " " + state.source_id);
  if (!is_browser(app))
    return true; // Spotify, VLC, foobar2000 and friends are music players.

  const std::string host = page_host(state);
  const std::string category = page_category(state);
  if (!host.empty()) {
    if (music_host(host))
      return true;
    // YouTube puts the video category into the page metadata ("Music",
    // "Education", "Entertainment", …) in English regardless of the UI
    // language. Music watched on plain youtube.com carries "Music" even
    // though the host itself is not music.youtube.com, so the category beats
    // the generic "video site" and "unknown page" verdicts.
    if (!category.empty())
      return category == "music";
    // A random page that happens to play audio is not evidence of music.
    return false;
  }

  // Browser session without a URL: album metadata separates music services
  // (Spotify Web, YouTube Music) from ordinary YouTube videos, which only
  // publish a title and a channel name.
  return !state.album.empty();
}

} // namespace prn
