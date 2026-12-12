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
// Winsock must come before Windows.h.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>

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

// ---------------------------------------------------------------------------
// Loopback SOCKS5 relay
//
// WinHTTP is the only TLS client on Windows here and it speaks HTTP proxies
// only. A VPN split tunnel that excludes this process (OBS and everything it
// starts) also takes YouTube's route away, while the same VPN usually keeps a
// SOCKS5 proxy listening on loopback. A CONNECT relay in front of that proxy
// lets WinHTTP reach YouTube again from an excluded process. The relay
// listens on loopback only, asks for nothing but the address WinHTTP wants,
// and is torn down with the request.
// ---------------------------------------------------------------------------

struct Socket {
  SOCKET value{INVALID_SOCKET};
  Socket() = default;
  explicit Socket(SOCKET handle) : value(handle) {}
  ~Socket() { close(); }
  Socket(const Socket &) = delete;
  Socket &operator=(const Socket &) = delete;
  void close()
  {
    if (value != INVALID_SOCKET) {
      closesocket(value);
      value = INVALID_SOCKET;
    }
  }
  SOCKET release()
  {
    const SOCKET handle = value;
    value = INVALID_SOCKET;
    return handle;
  }
};

bool winsock_ready()
{
  static const bool ready = [] {
    WSADATA data{};
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  return ready;
}

SOCKET connect_loopback(unsigned short port, int timeout_ms)
{
  if (!winsock_ready())
    return INVALID_SOCKET;
  Socket socket;
  socket.value = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (socket.value == INVALID_SOCKET)
    return INVALID_SOCKET;

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(port);

  // A non-blocking connect plus select bounds the attempt: a dead proxy on
  // loopback must not hold the lookup for the whole request timeout.
  u_long non_blocking = 1;
  ioctlsocket(socket.value, FIONBIO, &non_blocking);
  if (connect(socket.value, reinterpret_cast<sockaddr *>(&address),
              sizeof(address)) == SOCKET_ERROR &&
      WSAGetLastError() != WSAEWOULDBLOCK)
    return INVALID_SOCKET;

  fd_set writable;
  FD_ZERO(&writable);
  FD_SET(socket.value, &writable);
  timeval wait{0, static_cast<long>(std::max(1, timeout_ms)) * 1000};
  if (select(0, nullptr, &writable, nullptr, &wait) <= 0)
    return INVALID_SOCKET;

  int error = 0;
  int error_size = sizeof(error);
  if (getsockopt(socket.value, SOL_SOCKET, SO_ERROR,
                 reinterpret_cast<char *>(&error), &error_size) != 0 ||
      error != 0)
    return INVALID_SOCKET;

  non_blocking = 0;
  ioctlsocket(socket.value, FIONBIO, &non_blocking);
  return socket.release();
}

void set_socket_timeout(SOCKET socket, int timeout_ms)
{
  const DWORD value = static_cast<DWORD>(std::max(0, timeout_ms));
  setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO,
             reinterpret_cast<const char *>(&value), sizeof(value));
  setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO,
             reinterpret_cast<const char *>(&value), sizeof(value));
}

bool send_all(SOCKET socket, const void *data, std::size_t size)
{
  const char *bytes = static_cast<const char *>(data);
  while (size > 0) {
    const int sent = send(socket, bytes, static_cast<int>(size), 0);
    if (sent <= 0)
      return false;
    bytes += sent;
    size -= static_cast<std::size_t>(sent);
  }
  return true;
}

bool receive_all(SOCKET socket, void *data, std::size_t size)
{
  char *bytes = static_cast<char *>(data);
  while (size > 0) {
    const int received = recv(socket, bytes, static_cast<int>(size), 0);
    if (received <= 0)
      return false;
    bytes += received;
    size -= static_cast<std::size_t>(received);
  }
  return true;
}

// SOCKS5 greeting and CONNECT for one host. Reply bodies are drained so the
// relay can hand the socket to WinHTTP without leftover bytes.
bool socks_connect(SOCKET socket, const std::string &host, unsigned short port)
{
  const char greeting[] = {5, 1, 0};
  char methods[2] = {};
  if (!send_all(socket, greeting, sizeof(greeting)) ||
      !receive_all(socket, methods, sizeof(methods)) || methods[0] != 5 ||
      methods[1] != 0)
    return false;

  if (host.empty() || host.size() > 255)
    return false;
  std::string request;
  request.reserve(host.size() + 7);
  request.push_back(5); // version
  request.push_back(1); // connect
  request.push_back(0); // reserved
  request.push_back(3); // domain name, resolved by the proxy
  request.push_back(static_cast<char>(host.size()));
  request += host;
  request.push_back(static_cast<char>((port >> 8) & 0xff));
  request.push_back(static_cast<char>(port & 0xff));
  if (!send_all(socket, request.data(), request.size()))
    return false;

  char reply[3] = {};
  if (!receive_all(socket, reply, sizeof(reply)) || reply[0] != 5 || reply[1] != 0)
    return false;

  // ATYP follows the reserved byte; its length decides the rest of the reply.
  char type = 0;
  if (!receive_all(socket, &type, 1))
    return false;
  std::size_t remaining = 0;
  if (type == 1) {
    remaining = 6; // IPv4 address and port
  } else if (type == 4) {
    remaining = 18; // IPv6 address and port
  } else if (type == 3) {
    char length = 0;
    if (!receive_all(socket, &length, 1))
      return false;
    remaining = static_cast<std::size_t>(length) + 2;
  } else {
    return false;
  }
  char ignored[258] = {};
  return remaining == 0 || receive_all(socket, ignored, remaining);
}

// "CONNECT host:port HTTP/1.1" - the only request WinHTTP sends to a proxy.
bool parse_connect_target(const std::string &request, std::string &host,
                          unsigned short &port)
{
  constexpr const char *kPrefix = "CONNECT ";
  if (request.rfind(kPrefix, 0) != 0)
    return false;
  const std::size_t begin = std::char_traits<char>::length(kPrefix);
  const std::size_t space = request.find(' ', begin);
  if (space == std::string::npos)
    return false;
  const std::string target = request.substr(begin, space - begin);
  const std::size_t colon = target.rfind(':');
  if (colon == std::string::npos || colon == 0)
    return false;
  host = target.substr(0, colon);
  if (host.size() > 1 && host.front() == '[' && host.back() == ']')
    host = host.substr(1, host.size() - 2);

  const std::string digits = target.substr(colon + 1);
  if (digits.empty() || digits.size() > 5)
    return false;
  int number = 0;
  for (const char ch : digits) {
    if (ch < '0' || ch > '9')
      return false;
    number = number * 10 + (ch - '0');
  }
  if (number < 1 || number > 65535)
    return false;
  port = static_cast<unsigned short>(number);
  return true;
}

class SocksRelay {
public:
  SocksRelay() = default;
  ~SocksRelay() { stop(); }
  SocksRelay(const SocksRelay &) = delete;
  SocksRelay &operator=(const SocksRelay &) = delete;

  bool start(unsigned short proxy_port)
  {
    if (!winsock_ready())
      return false;
    Socket listener;
    listener.value = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener.value == INVALID_SOCKET)
      return false;

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (bind(listener.value, reinterpret_cast<sockaddr *>(&address),
             sizeof(address)) == SOCKET_ERROR ||
        listen(listener.value, 4) == SOCKET_ERROR)
      return false;

    sockaddr_in bound{};
    int size = sizeof(bound);
    if (getsockname(listener.value, reinterpret_cast<sockaddr *>(&bound), &size) ==
        SOCKET_ERROR)
      return false;

    port_ = ntohs(bound.sin_port);
    proxy_port_ = proxy_port;
    name_ = L"127.0.0.1:" + std::to_wstring(port_);
    listener_ = listener.release();
    worker_ = std::thread([this] { run(); });
    return port_ != 0;
  }

  // Proxy name for WinHttpOpen's NAMED_PROXY access type.
  const wchar_t *name() const { return name_.c_str(); }

  void stop()
  {
    stopped_.store(true);
    if (worker_.joinable())
      worker_.join();
    if (listener_ != INVALID_SOCKET) {
      closesocket(listener_);
      listener_ = INVALID_SOCKET;
    }
  }

private:
  void run()
  {
    while (!stopped_.load()) {
      fd_set readable;
      FD_ZERO(&readable);
      FD_SET(listener_, &readable);
      timeval wait{0, 200000};
      if (select(0, &readable, nullptr, nullptr, &wait) <= 0)
        continue;
      Socket client(accept(listener_, nullptr, nullptr));
      if (client.value != INVALID_SOCKET)
        serve(client.value);
    }
  }

  void serve(SOCKET client)
  {
    set_socket_timeout(client, 5000);
    std::string request;
    char chunk[1024];
    while (request.size() < 8192 &&
           request.find("\r\n\r\n") == std::string::npos) {
      const int received = recv(client, chunk, sizeof(chunk), 0);
      if (received <= 0)
        return;
      request.append(chunk, static_cast<std::size_t>(received));
    }

    std::string host;
    unsigned short port = 0;
    if (!parse_connect_target(request, host, port)) {
      static constexpr const char kBadRequest[] =
          "HTTP/1.1 400 Bad Request\r\n\r\n";
      send_all(client, kBadRequest, sizeof(kBadRequest) - 1);
      return;
    }

    Socket upstream(connect_loopback(proxy_port_, 5000));
    if (upstream.value == INVALID_SOCKET) {
      static constexpr const char kBadGateway[] =
          "HTTP/1.1 502 Bad Gateway\r\n\r\n";
      send_all(client, kBadGateway, sizeof(kBadGateway) - 1);
      return;
    }
    set_socket_timeout(upstream.value, 5000);
    if (!socks_connect(upstream.value, host, port)) {
      static constexpr const char kBadGateway[] =
          "HTTP/1.1 502 Bad Gateway\r\n\r\n";
      send_all(client, kBadGateway, sizeof(kBadGateway) - 1);
      return;
    }
    set_socket_timeout(upstream.value, 0);
    set_socket_timeout(client, 0);

    constexpr const char kEstablished[] =
        "HTTP/1.1 200 Connection Established\r\n\r\n";
    if (!send_all(client, kEstablished, sizeof(kEstablished) - 1))
      return;
    pump(client, upstream.value);
  }

  void pump(SOCKET client, SOCKET upstream)
  {
    char buffer[16384];
    bool client_open = true;
    bool upstream_open = true;
    while (!stopped_.load() && (client_open || upstream_open)) {
      fd_set readable;
      FD_ZERO(&readable);
      if (client_open)
        FD_SET(client, &readable);
      if (upstream_open)
        FD_SET(upstream, &readable);
      timeval wait{0, 200000};
      if (select(0, &readable, nullptr, nullptr, &wait) <= 0)
        continue;

      if (client_open && FD_ISSET(client, &readable)) {
        const int received = recv(client, buffer, sizeof(buffer), 0);
        if (received <= 0) {
          client_open = false;
          shutdown(upstream, SD_SEND);
        } else if (!send_all(upstream, buffer, static_cast<std::size_t>(received))) {
          upstream_open = false;
        }
      }
      if (upstream_open && FD_ISSET(upstream, &readable)) {
        const int received = recv(upstream, buffer, sizeof(buffer), 0);
        if (received <= 0) {
          upstream_open = false;
          shutdown(client, SD_SEND);
        } else if (!send_all(client, buffer, static_cast<std::size_t>(received))) {
          client_open = false;
        }
      }
    }
  }

  SOCKET listener_{INVALID_SOCKET};
  unsigned short port_{0};
  unsigned short proxy_port_{0};
  std::wstring name_;
  std::atomic<bool> stopped_{false};
  std::thread worker_;
};

// Loopback SOCKS5 ports worth asking: NymVPN's geo-exclusion proxy, Tor, and
// the common standalone proxy port. A positive answer is remembered, a miss is
// not, so a VPN connected later in the session is still found.
unsigned short local_socks_proxy_port()
{
  static std::atomic<unsigned short> known{0};
  const unsigned short cached = known.load();
  if (cached != 0)
    return cached;

  static const unsigned short candidates[] = {1081, 9050, 1080};
  for (const unsigned short port : candidates) {
    Socket socket(connect_loopback(port, 250));
    if (socket.value == INVALID_SOCKET)
      continue;
    set_socket_timeout(socket.value, 250);
    const char greeting[] = {5, 1, 0};
    char methods[2] = {};
    if (send_all(socket.value, greeting, sizeof(greeting)) &&
        receive_all(socket.value, methods, sizeof(methods)) && methods[0] == 5 &&
        methods[1] == 0) {
      known.store(port);
      return port;
    }
  }
  return 0;
}

// One HTTP attempt over an explicit WinHTTP access type. On failure it records
// the step, the WinHTTP error and the time spent, so a caller can tell DNS,
// proxy discovery, TLS and a slow body apart.
HttpResult send_attempt(const std::string &method, const HttpUrl &parsed,
                        const std::string &body, int timeout_ms,
                        std::size_t max_body_bytes,
                        const std::atomic<bool> *cancel, DWORD access_type,
                        const wchar_t *proxy_name = nullptr)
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
                              proxy_name ? proxy_name : WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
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

  // A split tunnel can exclude this process from the VPN and with it from any
  // route to YouTube, while the VPN's SOCKS5 proxy stays reachable over
  // loopback. WinHTTP cannot speak SOCKS5, so the relay in front of it makes
  // that proxy usable. An answer that reaches the server is kept; anything
  // else falls through to the system route, which stays the default.
  std::string socks_stage;
  int socks_elapsed = 0;
  const unsigned short socks_port = local_socks_proxy_port();
  if (socks_port != 0) {
    SocksRelay relay;
    if (relay.start(socks_port)) {
      HttpResult relayed =
          send_attempt(method, parsed, body, timeout_ms, max_body_bytes, cancel,
                       WINHTTP_ACCESS_TYPE_NAMED_PROXY, relay.name());
      relay.stop();
      if (relayed.status >= 200 && relayed.status < 300) {
        relayed.stage.clear();
        relayed.error_code = 0;
        return relayed;
      }
      if (cancel && cancel->load())
        return relayed;
      socks_stage = "socks proxy " + std::to_string(socks_port) + ": " +
                    (relayed.stage.empty() ? "HTTP " + std::to_string(relayed.status)
                                           : relayed.stage) +
                    ", error " + std::to_string(relayed.error_code) + ", " +
                    std::to_string(relayed.elapsed_ms) + " ms";
      socks_elapsed = relayed.elapsed_ms;
    }
  }

  // The YouTube lookup honours the system proxy settings next. Automatic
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
    const std::string prefix =
        socks_stage.empty() ? std::string() : socks_stage + " -> ";
    direct.stage = prefix + "automatic proxy: " + automatic.stage + ", error " +
                   std::to_string(automatic.error_code) + ", " +
                   std::to_string(automatic.elapsed_ms) + " ms -> direct: " +
                   direct.stage;
  }
  direct.elapsed_ms += automatic.elapsed_ms + socks_elapsed;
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
