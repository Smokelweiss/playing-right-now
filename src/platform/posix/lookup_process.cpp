/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The VPN split-tunnel problem this helper solves is Windows-specific, so the
 * lookup stays in-process everywhere else.
 */
#include "core/lookup_process.hpp"

namespace prn {

bool run_external_lookup(const std::string &, const std::string &,
                         const std::atomic<bool> *, ExternalLookup &out)
{
  out.outcome = LookupOutcome::Unknown;
  out.error.clear();
  return false;
}

bool run_external_identify(const std::string &, const std::string &, int64_t,
                           const std::atomic<bool> *, ExternalIdentify &out)
{
  out.verdict = IdentifyVerdict::Unknown;
  out.title.clear();
  out.error.clear();
  out.transport_failure = false;
  return false;
}

// The helper is not shipped on other platforms; lookups stay in-process.
bool external_lookup_available()
{
  return false;
}

} // namespace prn
