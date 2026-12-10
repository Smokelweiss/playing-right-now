/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Appends a candidate reported by the optional browser extension. The
 * extension talks to a native messaging host that writes a small JSON file;
 * the plugin only reads that file. No socket is opened, no data leaves the
 * machine, and the browser never talks to OBS directly.
 */
#pragma once

#include "platform_interface.hpp"

#include <memory>

namespace prn {

// Absolute path of the state file shared with the native messaging host.
// Must stay in sync with tools/install-extension.ps1 / .sh and extension/README.md.
std::string extension_state_path();

// Wraps a backend and appends the extension candidate when it is fresh.
std::unique_ptr<DetectionService> with_extension(
    std::unique_ptr<DetectionService> primary);

} // namespace prn
