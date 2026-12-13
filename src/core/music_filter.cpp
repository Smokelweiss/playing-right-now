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

// Browsers publish SMTC sessions for every tab that plays audio, including
// ordinary videos. No other app class needs the heuristic.
//
// Mozilla-derived browsers (Firefox, LibreWolf, Waterfox) report an opaque
// Application User Model ID instead of a readable name, and private windows
// append ";PrivateBrowsingAUMID". The hashes below are the AUMIDs those
// builds register with Windows (checked with Get-StartApps).
bool is_browser_app(const std::string &app)
{
  const std::string id = lower_ascii(app);
  return contains(id, "chrome") || contains(id, "chromium") ||
         contains(id, "msedge") || contains(id, "edge") ||
         contains(id, "firefox") || contains(id, "librewolf") ||
         contains(id, "waterfox") || contains(id, "opera") ||
         contains(id, "brave") || contains(id, "vivaldi") ||
         contains(id, "yandexbrowser") || contains(id, "safari") ||
         contains(id, "privatebrowsingaumid") ||
         contains(id, "83c1c0f3fa8524b1") || // LibreWolf
         contains(id, "ca9422711ae1a81c") || // Firefox Developer Edition
         contains(id, "308046b0af4a39cb");   // Firefox
}

MusicVerdict classify_music(const NowPlayingState &state)
{
  const std::string app =
      lower_ascii(state.app_name + " " + state.app_id + " " + state.source_id);
  const std::string media_type = lower_ascii(state.media_type);

  if (!is_browser_app(app)) {
    // Windows already classifies what a desktop player streams. A player
    // showing a movie or a still image is not music; everything else is.
    return media_type == "video" || media_type == "image"
               ? MusicVerdict::NotMusic
               : MusicVerdict::Music;
  }

  const std::string host = page_host(state);
  const std::string category = page_category(state);
  if (!host.empty()) {
    if (music_host(host))
      return MusicVerdict::Music;
    // YouTube puts the video category into the page metadata ("Music",
    // "Education", "Entertainment", …) in English regardless of the UI
    // language. Music watched on plain youtube.com carries "Music" even
    // though the host itself is not music.youtube.com, so the category beats
    // the generic "video site" and "unknown page" verdicts.
    if (!category.empty())
      return category == "music" ? MusicVerdict::Music : MusicVerdict::NotMusic;
    // Plain youtube.com without a category: only YouTube knows whether the
    // video is music, so ask it instead of guessing.
    if (host_is(host, "youtube.com") || host_is(host, "youtu.be"))
      return MusicVerdict::NeedsLookup;
    // A random page that happens to play audio is not evidence of music.
    return MusicVerdict::NotMusic;
  }

  // Browser session without a page URL (the usual Firefox/LibreWolf case).
  // Web music services publish an album; everything else, including plain
  // youtube.com, has to be checked against YouTube's own music metadata.
  if (!state.album.empty())
    return MusicVerdict::Music;
  if (state.title.empty() && state.artist.empty())
    return MusicVerdict::NotMusic;
  return MusicVerdict::NeedsLookup;
}

} // namespace prn
