/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/version.hpp"

#ifndef PRN_VERSION
#define PRN_VERSION "0.0.0-dev"
#endif

namespace prn {

const char *version_string() { return PRN_VERSION; }

} // namespace prn
