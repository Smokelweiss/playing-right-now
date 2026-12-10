/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * WinHTTP implementation of the local HTTP client. WinHTTP is part of the
 * operating system, so the adapters add no third-party dependency.
 */
#include "core/http_client.hpp"

#include <Windows.h>
#include <winhttp.h>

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

} // namespace

HttpResult http_get(const std::string &url, int timeout_ms)
{
  HttpResult result;
  HttpUrl parsed;
  if (!parse_http_url(url, parsed))
    return result;
  if (timeout_ms <= 0)
    timeout_ms = 400;

  Handle session;
  session.value = WinHttpOpen(L"PlayingRightNow/1.0",
                              WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session.value)
    return result;

  WinHttpSetTimeouts(session.value, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

  Handle connection;
  connection.value = WinHttpConnect(session.value, widen(parsed.host).c_str(),
                                    parsed.port, 0);
  if (!connection.value)
    return result;

  Handle request;
  request.value = WinHttpOpenRequest(connection.value, L"GET",
                                     widen(parsed.path).c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     0);
  if (!request.value)
    return result;

  if (!parsed.user.empty() || !parsed.password.empty()) {
    WinHttpSetCredentials(request.value, WINHTTP_AUTH_TARGET_SERVER,
                          WINHTTP_AUTH_SCHEME_BASIC, widen(parsed.user).c_str(),
                          widen(parsed.password).c_str(), nullptr);
  }

  WinHttpAddRequestHeaders(request.value, L"Connection: close",
                           static_cast<DWORD>(-1L),
                           WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

  if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                          WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
    return result;

  if (!WinHttpReceiveResponse(request.value, nullptr))
    return result;

  DWORD status = 0;
  DWORD status_size = sizeof(status);
  if (!WinHttpQueryHeaders(request.value,
                           WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                           WINHTTP_NO_HEADER_INDEX))
    return result;
  result.status = static_cast<int>(status);

  while (true) {
    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(request.value, &available))
      break;
    if (available == 0)
      break;
    // A hostile or buggy local server must not be able to exhaust memory.
    constexpr DWORD kMaxBody = 4u * 1024u * 1024u;
    if (available > kMaxBody || result.body.size() + available > kMaxBody)
      break;

    std::string chunk(available, '\0');
    DWORD read = 0;
    if (!WinHttpReadData(request.value, chunk.data(), available, &read))
      break;
    chunk.resize(read);
    result.body += chunk;
  }

  return result;
}

} // namespace prn
