/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Optional HTTP adapters for players that do not publish a system media
 * session. They are probed on their own thread, so a hung player web
 * interface can never stall the OBS overlay or the SMTC/MPRIS polling.
 */
#pragma once

#include "platform_interface.hpp"

#include <memory>

namespace prn {

// Wraps the platform's primary backend and appends the adapter states.
// Adapter endpoints are configured through environment variables:
//   PRN_VLC_URL / PRN_VLC_PASSWORD
//   PRN_MPC_URL
//   PRN_BEEFWEB_URL
std::unique_ptr<DetectionService> with_http_adapters(
    std::unique_ptr<DetectionService> primary);

} // namespace prn
