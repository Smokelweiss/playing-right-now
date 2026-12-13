/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/overlay_hold.hpp"

namespace prn {

bool should_hold_frame(const HoldContext &ctx)
{
  return ctx.published && ctx.published_web && ctx.overlay_ready &&
         !ctx.still_reported && ctx.has_title && ctx.same_settings &&
         ctx.last_playing_ms > 0 && ctx.now_ms - ctx.last_playing_ms < ctx.pause_grace_ms;
}

} // namespace prn
