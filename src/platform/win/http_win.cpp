/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * WinHTTP implementation of the HTTP client. WinHTTP is part of the operating
 * system, so the adapters add no third-party dependency.
 */
#include "core/http_client.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cstdlib>
#include <string>

namespace prn {

namespace {

struct Handle {
  HINTERNET value{nullptr};
  ~Handle() { close(); }
  void close()
  {
    if (value) {
      WinHttpCloseHandle(value);
      value = nullptr;
    }
  }
};

std::wstring widen(const std::string &text)
{
  if (text.empty())
    return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                       static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                      out.data(), size);
  return out;
}

int64_t monotonic_ms()
{
  return static_cast<int64_t>(GetTickCount64());
}

// One HTTP attempt over an explicit WinHTTP access type. On failure it records
// the step, the WinHTTP error and the time spent, so a caller can tell DNS,
// proxy discovery, TLS and a slow body apart.
HttpResult send_attempt(const std::string &method, const HttpUrl &parsed,
                        const std::string &body, int timeout_ms,
                        std::size_t max_body_bytes,
                        const std::atomic<bool> *cancel, DWORD access_type)
{
  HttpResult result;
  const int64_t started = monotonic_ms();
  const auto elapsed = [&] {
    return static_cast<int>(monotonic_ms() - started);
  };
  const auto fail = [&](const char *stage) {
    const int error = static_cast<int>(GetLastError());
    result.error_code = error;
    result.stage = stage;
    result.elapsed_ms = elapsed();
    return result;
  };
  const auto cancelled = [&] {
    result.stage = "cancelled";
    result.elapsed_ms = elapsed();
    return result;
  };
  // Every WinHTTP operation may use whatever budget is left of the request, so
  // a single call cannot last four times the configured timeout.
  const auto apply_timeouts = [&](HINTERNET session) {
    const int left = std::max(1, timeout_ms - elapsed());
    WinHttpSetTimeouts(session, left, left, left, left);
  };

  Handle session;
  session.value = WinHttpOpen(L"PlayingRightNow/1.0", access_type,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session.value)
    return fail("open-session");
  apply_timeouts(session.value);

  if (cancel && cancel->load())
    return cancelled();

  Handle connection;
  connection.value = WinHttpConnect(session.value, widen(parsed.host).c_str(),
                                    parsed.port, 0);
  if (!connection.value)
    return fail("connect");

  if (cancel && cancel->load())
    return cancelled();

  const DWORD flags = parsed.secure ? WINHTTP_FLAG_SECURE : 0;
  Handle request;
  request.value = WinHttpOpenRequest(connection.value, widen(method).c_str(),
                                     widen(parsed.path).c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     flags);
  if (!request.value)
    return fail("open-request");

  if (!parsed.user.empty() || !parsed.password.empty()) {
    WinHttpSetCredentials(request.value, WINHTTP_AUTH_TARGET_SERVER,
                          WINHTTP_AUTH_SCHEME_BASIC, widen(parsed.user).c_str(),
                          widen(parsed.password).c_str(), nullptr);
  }

  WinHttpAddRequestHeaders(request.value, L"Connection: close",
                           static_cast<DWORD>(-1L),
                           WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
  if (!body.empty()) {
    WinHttpAddRequestHeaders(request.value,
                             L"Content-Type: application/json; charset=utf-8",
                             static_cast<DWORD>(-1L),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
  }

  const DWORD body_size = static_cast<DWORD>(body.size());
  if (cancel && cancel->load())
    return cancelled();
  apply_timeouts(session.value);
  if (!WinHttpSendRequest(
          request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
          body.empty() ? WINHTTP_NO_REQUEST_DATA
                       : const_cast<char *>(body.data()),
          body_size, body_size, 0))
    return fail("send");

  if (cancel && cancel->load())
    return cancelled();
  apply_timeouts(session.value);
  if (!WinHttpReceiveResponse(request.value, nullptr))
    return fail("receive");

  DWORD status = 0;
  DWORD status_size = sizeof(status);
  if (!WinHttpQueryHeaders(request.value,
                           WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                           WINHTTP_NO_HEADER_INDEX))
    return fail("status");
  result.status = static_cast<int>(status);

  // A hostile or buggy server must not be able to exhaust memory. A caller
  // that only needs the first part of a large answer can set a lower limit and
  // the connection is closed as soon as it is reached.
  constexpr std::size_t kMaxBody = 4u * 1024u * 1024u;
  const std::size_t cap =
      max_body_bytes == 0 ? kMaxBody : std::min(max_body_bytes, kMaxBody);
  while (result.body.size() < cap) {
    if (cancel && cancel->load())
      break;
    apply_timeouts(session.value);
    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(request.value, &available)) {
      if (result.body.empty())
        return fail("body");
      break;
    }
    if (available == 0)
      break;
    const std::size_t want =
        std::min<std::size_t>(available, cap - result.body.size());

    std::string chunk(want, '\0');
    DWORD read = 0;
    if (!WinHttpReadData(request.value, chunk.data(),
                         static_cast<DWORD>(want), &read)) {
      if (result.body.empty())
        return fail("body");
      break;
    }
    if (read == 0)
      break;
    chunk.resize(read);
    result.body += chunk;
  }

  result.elapsed_ms = elapsed();
  return result;
}

HttpResult send_request(const std::string &method, const std::string &url,
                        const std::string &body, int timeout_ms,
                        std::size_t max_body_bytes,
                        const std::atomic<bool> *cancel)
{
  HttpUrl parsed;
  if (!parse_http_url(url, parsed)) {
    HttpResult invalid;
    invalid.stage = "parse-url";
    return invalid;
  }
  if (cancel && cancel->load()) {
    HttpResult invalid;
    invalid.stage = "cancelled";
    return invalid;
  }
  if (timeout_ms <= 0)
    timeout_ms = 400;

  // Localhost player adapters must never go through a system proxy.
  if (!parsed.secure)
    return send_attempt(method, parsed, body, timeout_ms, max_body_bytes,
                        cancel, WINHTTP_ACCESS_TYPE_NO_PROXY);

  // The YouTube lookup honours the system proxy settings first. Automatic
  // proxy discovery is the usual reason a request that answers within a second
  // from a standalone process times out inside a host process, so a transport
  // failure is retried once over a direct connection.
  const HttpResult automatic =
      send_attempt(method, parsed, body, timeout_ms, max_body_bytes, cancel,
                   WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY);
  if (automatic.status != 0 || (cancel && cancel->load()))
    return automatic;

  HttpResult direct = send_attempt(method, parsed, body, timeout_ms,
                                   max_body_bytes, cancel,
                                   WINHTTP_ACCESS_TYPE_NO_PROXY);
  if (direct.status != 0) {
    direct.stage.clear();
    direct.error_code = 0;
  } else {
    direct.stage = "automatic proxy: " + automatic.stage + ", error " +
                   std::to_string(automatic.error_code) + ", " +
                   std::to_string(automatic.elapsed_ms) + " ms -> direct: " +
                   direct.stage;
  }
  direct.elapsed_ms += automatic.elapsed_ms;
  return direct;
}

} // namespace

HttpResult http_get(const std::string &url, int timeout_ms)
{
  return send_request("GET", url, {}, timeout_ms, 0, nullptr);
}

HttpResult http_post_json(const std::string &url, const std::string &body,
                          int timeout_ms, std::size_t max_body_bytes,
                          const std::atomic<bool> *cancel)
{
  return send_request("POST", url, body, timeout_ms, max_body_bytes, cancel);
}

} // namespace prn
