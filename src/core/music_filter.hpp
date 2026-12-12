/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Decides whether a detected session is music. SMTC sessions from browsers
 * carry no page URL, so the only portable signals are the album metadata and
 * the track length: music services publish an album, while ordinary videos are
 * mostly longer than a song. Extension sessions do carry the page host and, for
 * YouTube, the page category (`Music`, `Education`, …); both are exact enough
 * to override the heuristic.
 */
#pragma once

#include "core/nowplaying_state.hpp"

#include <cstdint>

namespace prn {

// Default length limit for a browser session that carries no page information.
// Songs fit comfortably; an 82-minute video does not.
constexpr int64_t kDefaultBrowserMaxMs = 10 * 60 * 1000;

bool looks_like_music(const NowPlayingState &state,
                      int64_t browser_max_ms = kDefaultBrowserMaxMs);

} // namespace prn
