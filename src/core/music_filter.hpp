/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Decides whether a detected session is music. SMTC sessions from browsers
 * carry no page URL, so the only portable signal is the album metadata: music
 * services publish it, ordinary YouTube videos do not. Extension sessions do
 * carry the page host (the host process stores it in `appId`), which is exact.
 */
#pragma once

#include "core/nowplaying_state.hpp"

namespace prn {

bool looks_like_music(const NowPlayingState &state);

} // namespace prn
