/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Title clean-up shared by the media backends and the overlay worker.
 */
#pragma once

#include <string>

namespace prn {

// Removes a leading "Artist - " (also "Artist – ", "Artist — ", "Artist | ",
// "Artist: ") when the title repeats the artist the player already reports.
// SMTC sessions of web players often carry the artist inside both fields,
// which would render as "Rick Astley - Rick Astley - Never Gonna…" in the
// overlay. A title that only differs in separator style is left untouched.
std::string strip_artist_prefix(const std::string &title, const std::string &artist);

// True when two titles are the same track written differently: the visible
// words agree and only release words such as "official video", "music video",
// "4K remaster", "lyrics", "audio" or a year differ. YouTube rewrites these
// while a page loads, and treating the rewrite as a new track re-ran the
// lookup and restarted the overlay entry animation.
bool same_track_variant(const std::string &title_a, const std::string &title_b);

} // namespace prn
