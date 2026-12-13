/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Decides whether a detected session is music. SMTC sessions from browsers
 * carry no page URL, so plain youtube.com cannot be classified locally: those
 * sessions are reported as NeedsLookup and the worker asks YouTube itself.
 * Extension sessions do carry the page host and, for YouTube, the page
 * category (`Music`, `Education`, …), which are exact enough on their own.
 */
#pragma once

#include "core/nowplaying_state.hpp"

namespace prn {

enum class MusicVerdict {
  Music,      // The session is music.
  NotMusic,   // The session is not music (a video, an image, an unknown page).
  NeedsLookup // A browser session that only YouTube can classify.
};

MusicVerdict classify_music(const NowPlayingState &state);

// True when the app name/id is a browser, whose SMTC sessions represent tabs.
// The check is case-insensitive; callers may pass the raw concatenation of the
// app name, app id and source id.
bool is_browser_app(const std::string &app);

} // namespace prn
