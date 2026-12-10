/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Source filter: a comma separated, case-insensitive wildcard list matched
 * against the stable source id, the raw app id and the display app name.
 * Empty filter means "accept everything".
 */
#pragma once

#include "core/nowplaying_state.hpp"

#include <string>

namespace prn {

bool source_matches(const NowPlayingState &state, const std::string &filter);

} // namespace prn
