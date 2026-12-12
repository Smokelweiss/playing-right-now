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

HttpResult send_request(const std::string &method, const std::string &url,
                        const std::string &body, int timeout_ms,
                        std::size_t max_body_bytes,
                        const std::atomic<bool> *cancel)
{
  HttpResult result;
  HttpUrl parsed;
  if (!parse_http_url(url, parsed))
    return result;
  if (cancel && cancel->load())
    return result;
  if (timeout_ms <= 0)
    timeout_ms = 400;

  // WinHTTP applies each timeout independently, so four equal values would
  // allow a single request to take four times longer than intended. The lookup
  // runs on the OBS worker thread, and on a machine that is encoding video at
  // the same time a connection setup regularly needs more than one second;
  // these values were raised after lookups failed inside OBS while the same
  // requests succeeded from a standalone process.
  constexpr int kConnectMs = 2000;
  constexpr int kSendMs = 2500;
  constexpr int kReceiveMs = 3000;

  Handle session;
  // Localhost player adapters must never go through a system proxy. The
  // YouTube lookup, however, should honour the user's proxy configuration.
  const DWORD access_type = parsed.secure ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
                                          : WINHTTP_ACCESS_TYPE_NO_PROXY;
  session.value = WinHttpOpen(L"PlayingRightNow/1.0", access_type,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session.value) {
    result.error_code = static_cast<int>(GetLastError());
    return result;
  }
  WinHttpSetTimeouts(session.value, kConnectMs,
                     std::min(timeout_ms, kConnectMs),
                     std::min(timeout_ms, kSendMs),
                     std::min(timeout_ms, kReceiveMs));

  if (cancel && cancel->load())
    return result;

  Handle connection;
  connection.value = WinHttpConnect(session.value, widen(parsed.host).c_str(),
                                    parsed.port, 0);
  if (!connection.value) {
    result.error_code = static_cast<int>(GetLastError());
    return result;
  }

  if (cancel && cancel->load())
    return result;

  const DWORD flags = parsed.secure ? WINHTTP_FLAG_SECURE : 0;
  Handle request;
  request.value = WinHttpOpenRequest(connection.value, widen(method).c_str(),
                                     widen(parsed.path).c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     flags);
  if (!request.value) {
    result.error_code = static_cast<int>(GetLastError());
    return result;
  }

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
    return result;
  if (!WinHttpSendRequest(
          request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
          body.empty() ? WINHTTP_NO_REQUEST_DATA
                       : const_cast<char *>(body.data()),
          body_size, body_size, 0)) {
    result.error_code = static_cast<int>(GetLastError());
    return result;
  }

  if (cancel && cancel->load())
    return result;
  if (!WinHttpReceiveResponse(request.value, nullptr)) {
    result.error_code = static_cast<int>(GetLastError());
    return result;
  }

  DWORD status = 0;
  DWORD status_size = sizeof(status);
  if (!WinHttpQueryHeaders(request.value,
                           WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                           WINHTTP_NO_HEADER_INDEX)) {
    result.error_code = static_cast<int>(GetLastError());
    return result;
  }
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
    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(request.value, &available)) {
      if (result.body.empty())
        result.error_code = static_cast<int>(GetLastError());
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
        result.error_code = static_cast<int>(GetLastError());
      break;
    }
    if (read == 0)
      break;
    chunk.resize(read);
    result.body += chunk;
  }

  return result;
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
