/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Browser window titles as a source of the playing page title.
 *
 * Firefox and LibreWolf publish a Windows media session (SMTC) whose title is
 * pinned to the first video of the session and is not rewritten when the page
 * starts another one: the artist, the length and the position belong to the
 * new video while the title still names the old one. The window title always
 * names the active tab, so it is the only on-machine truth the plugin can use.
 * Reading a window caption is not page content: it is the very string Windows
 * paints in the task bar, needs no extension and leaves no data behind.
 *
 * The exposed string helper is platform independent so the suffix rules can be
 * unit tested everywhere; window enumeration exists only on Windows.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace prn {

// Removes the "<page> - <site>" suffix a browser appends to its window title
// and returns the page title for a media site the plugin understands (YouTube
// and YouTube Music). Returns false for every other caption, e.g. a search
// page ("YouTube"), a settings tab or an unrelated window, so a title can
// never be fabricated from a caption that does not name a video.
bool strip_media_page_suffix(const std::string &window_title, std::string &page_title);

// Page titles of the browser windows owned by `pid`'s executable. Returns
// false when `pid` does not belong to a known browser or when the platform has
// no window enumeration (the caller then keeps the media-session title).
// Titles are deduplicated and the longest comes first: a browser may own
// several windows and only one of them can name the video that is playing.
bool browser_page_titles(int32_t pid, std::vector<std::string> &page_titles);

} // namespace prn
