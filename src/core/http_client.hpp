/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Minimal HTTP/1.1 client used by the player web-interface adapters and the
 * optional YouTube music lookup. Player adapters are on localhost; the lookup
 * uses https://www.youtube.com (WinHTTP on Windows, plain sockets elsewhere).
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace prn {

struct HttpUrl {
  std::string host;
  std::uint16_t port{80};
  bool secure{false};
  std::string path{"/"}; // includes the query string
  std::string user;
  std::string password;
};

// Returns false for non-http(s) URLs and URLs missing a host.
bool parse_http_url(const std::string &url, HttpUrl &out);

struct HttpResult {
  int status{0}; // 0 when the request never reached the server
  // Win32/WinHTTP error behind an empty answer (0 when not applicable).
  // 12002 = timeout, 12007 = host not resolved, 12029 = connect failed,
  // 12175 = TLS failure. Shown in the lookup warning to explain a status 0.
  int error_code{0};
  // Step that failed ("connect", "send", "receive", "body", ...), empty on a
  // request that reached the server. Diagnostics only.
  std::string stage;
  int elapsed_ms{0};
  std::string body;

  bool ok() const { return status >= 200 && status < 300; }
};

// Blocking GET with bounded timeouts. Safe to call only from the polling
// thread; adapters have short timeouts so a hung player cannot stall the
// overlay for long.
HttpResult http_get(const std::string &url, int timeout_ms);

// Blocking POST with a JSON body. `max_body_bytes` stops reading once the
// response exceeds that many bytes; YouTube search answers are over a megabyte
// but the first results fit in a small prefix, so the caller can abort early.
// `cancel` (optional) is polled between network operations so the worker can
// abandon a lookup when OBS shuts the source down.
HttpResult http_post_json(const std::string &url, const std::string &body,
                          int timeout_ms, std::size_t max_body_bytes = 0,
                          const std::atomic<bool> *cancel = nullptr);

std::string base64_encode(const std::string &value);

} // namespace prn
