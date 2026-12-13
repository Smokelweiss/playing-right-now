/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Out-of-process YouTube lookup.
 *
 * Some VPN clients keep a single application off the tunnel by image path
 * (NymVPN and WireGuard split tunnels do). Such an application inherits the
 * untunnelled DNS and route, which is exactly what a browser-blocked network
 * does not answer; the YouTube lookup then never leaves the machine even
 * though the very same request succeeds elsewhere. A child process has its own
 * image path and is not excluded, so the plugin asks the bundled helper to run
 * the lookup and reads the verdict back.
 *
 * The helper protocol is deliberately tiny: the plugin writes the title and
 * the artist as two UTF-8 lines on stdin, and the helper answers with one
 * verdict line (`music`, `not-music` or `unknown`), an optional diagnostic
 * line and, for `unknown`, an optional `transport` marker line when YouTube
 * could not be reached. No JSON, no dates, no locale.
 */
#pragma once

#include <atomic>
#include <string>

#include "core/youtube_music.hpp"

namespace prn {

struct ExternalLookup {
  LookupOutcome outcome{LookupOutcome::Unknown};
  // Diagnostic printed by the helper; empty when the verdict was conclusive
  // or the helper kept quiet.
  std::string error;
  // The helper answered `unknown` because YouTube could not be reached, not
  // because the title did not match. Kept apart so a no-match never trips the
  // circuit breaker that exists for real network failures.
  bool transport_failure{false};
};

// Reads the helper's stdout. Returns false when the first line is not a
// verdict, which means the helper answered nothing useful.
bool parse_helper_answer(const std::string &text, ExternalLookup &out);

// Runs the lookup helper that sits next to the plugin and fills `out`.
// Returns false when the helper is missing, cannot start, is cancelled or
// prints no verdict; the caller then falls back to the in-process lookup.
bool run_external_lookup(const std::string &title, const std::string &artist,
                         const std::atomic<bool> *cancel, ExternalLookup &out);

// The helper itself disables delegation before it looks anything up, so a
// mistake here can never spawn a chain of helper processes.
void set_external_lookup_allowed(bool allowed);
bool external_lookup_enabled();

// True when the lookup helper exists where run_external_lookup() expects it.
// Used for the one-line load-time log, so a missing helper is not mistaken for
// a network failure.
bool external_lookup_available();

} // namespace prn
