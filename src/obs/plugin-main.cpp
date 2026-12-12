/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Plugin entry point. Registers the "Playing Right Now" source.
 */
#include "obs/nowplaying_source.hpp"
#include "core/lookup_process.hpp"
#include "core/version.hpp"

#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("playing-right-now", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
  return "Automatic now-playing detection for any player, browser or media app.";
}

MODULE_EXPORT const char *obs_module_name(void) { return "Playing Right Now"; }

bool obs_module_load(void)
{
  blog(LOG_INFO, "[playing-right-now] version %s loaded", prn::version_string());
  // A split-tunnel VPN that keeps obs64.exe off the tunnel also takes away the
  // DNS route the lookup needs, so the plugin prefers the helper next to it.
  // Say once which path is in use instead of leaving the operator guessing.
  if (prn::external_lookup_available())
    blog(LOG_INFO, "[playing-right-now] YouTube lookup: helper process");
  else
    blog(LOG_WARNING,
         "[playing-right-now] YouTube lookup helper is missing next to the "
         "plugin; lookups run inside OBS and may fail behind a VPN split tunnel");
  return prn::register_nowplaying_source();
}

void obs_module_unload(void) { blog(LOG_INFO, "[playing-right-now] unloaded"); }
