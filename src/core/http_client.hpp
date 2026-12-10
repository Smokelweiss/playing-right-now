/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Minimal HTTP/1.1 GET client used by the player web-interface adapters.
 * Only plain http:// is supported: every adapter endpoint is on localhost.
 */
#pragma once

#include <cstdint>
#include <string>

namespace prn {

struct HttpUrl {
  std::string host;
  std::uint16_t port{80};
  std::string path{"/"}; // includes the query string
  std::string user;
  std::string password;
};

// Returns false for non-http(s) URLs and URLs missing a host.
bool parse_http_url(const std::string &url, HttpUrl &out);

struct HttpResult {
  int status{0}; // 0 when the request never reached the server
  std::string body;

  bool ok() const { return status >= 200 && status < 300; }
};

// Blocking GET with bounded timeouts. Safe to call only from the polling
// thread; adapters have short timeouts so a hung player cannot stall the
// overlay for long.
HttpResult http_get(const std::string &url, int timeout_ms);

std::string base64_encode(const std::string &value);

} // namespace prn
