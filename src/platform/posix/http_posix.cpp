/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * POSIX implementation of the local HTTP client (Linux and macOS).
 * Plain sockets only: the adapters talk to 127.0.0.1 over unencrypted HTTP.
 */
#include "core/http_client.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace prn {

namespace {

class Socket {
 public:
  explicit Socket(int fd) : fd_(fd) {}
  ~Socket() { close(); }
  Socket(const Socket &) = delete;
  Socket &operator=(const Socket &) = delete;

  int get() const { return fd_; }
  void close()
  {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

 private:
  int fd_;
};

int bounded_connect(const std::string &host, std::uint16_t port, int timeout_ms)
{
  struct addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  char port_text[8];
  std::snprintf(port_text, sizeof(port_text), "%u", static_cast<unsigned>(port));

  struct addrinfo *addresses = nullptr;
  if (getaddrinfo(host.c_str(), port_text, &hints, &addresses) != 0 || !addresses)
    return -1;

  int fd = -1;
  for (struct addrinfo *it = addresses; it; it = it->ai_next) {
    fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (fd < 0)
      continue;

    const int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    const int rc = ::connect(fd, it->ai_addr, it->ai_addrlen);
    if (rc == 0) {
      ::fcntl(fd, F_SETFL, flags);
      break;
    }
    if (errno != EINPROGRESS) {
      ::close(fd);
      fd = -1;
      continue;
    }

    struct pollfd pfd{fd, POLLOUT, 0};
    const int ready = ::poll(&pfd, 1, timeout_ms);
    if (ready == 1 && (pfd.revents & POLLOUT)) {
      int error = 0;
      socklen_t error_size = sizeof(error);
      if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_size) == 0 && error == 0) {
        ::fcntl(fd, F_SETFL, flags);
        break;
      }
    }
    ::close(fd);
    fd = -1;
  }

  freeaddrinfo(addresses);
  return fd;
}

void set_timeouts(int fd, int timeout_ms)
{
  struct timeval timeout{};
  timeout.tv_sec = timeout_ms / 1000;
  timeout.tv_usec = (timeout_ms % 1000) * 1000;
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

int parse_status(const std::string &response)
{
  const size_t space = response.find(' ');
  if (space == std::string::npos)
    return 0;
  int status = 0;
  for (size_t i = space + 1; i < response.size(); ++i) {
    const char c = response[i];
    if (c < '0' || c > '9')
      break;
    status = status * 10 + (c - '0');
  }
  return status;
}

} // namespace

namespace {

bool send_all(int fd, const char *data, std::size_t size)
{
  std::size_t sent = 0;
  while (sent < size) {
    const ssize_t n = ::send(fd, data + sent, size - sent, 0);
    if (n <= 0)
      return false;
    sent += static_cast<std::size_t>(n);
  }
  return true;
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
  // Plain sockets cannot encrypt traffic; the YouTube music lookup runs on
  // Windows through WinHTTP. Never send an https request in cleartext.
  if (parsed.secure)
    return result;
  if (timeout_ms <= 0)
    timeout_ms = 400;

  const int fd = bounded_connect(parsed.host, parsed.port, timeout_ms);
  if (fd < 0)
    return result;
  Socket socket(fd);
  set_timeouts(fd, timeout_ms);

  std::string head = method + " " + parsed.path + " HTTP/1.1\r\n";
  head += "Host: " + parsed.host + "\r\n";
  head += "User-Agent: PlayingRightNow/1.0\r\n";
  head += "Accept: application/json\r\n";
  head += "Connection: close\r\n";
  if (!body.empty()) {
    head += "Content-Type: application/json; charset=utf-8\r\n";
    head += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  }
  if (!parsed.user.empty() || !parsed.password.empty())
    head += "Authorization: Basic " +
            base64_encode(parsed.user + ":" + parsed.password) + "\r\n";
  head += "\r\n";

  if (!send_all(fd, head.data(), head.size()))
    return result;
  if (!body.empty() && !send_all(fd, body.data(), body.size()))
    return result;

  std::string response;
  constexpr std::size_t kHardCap = 4u * 1024u * 1024u;
  const std::size_t cap =
      max_body_bytes == 0 ? kHardCap : std::min(max_body_bytes, kHardCap);
  char chunk[4096];
  while (response.size() < cap) {
    if (cancel && cancel->load())
      break;
    const std::size_t want =
        std::min<std::size_t>(sizeof(chunk), cap - response.size());
    const ssize_t n = ::recv(fd, chunk, want, 0);
    if (n <= 0)
      break;
    response.append(chunk, static_cast<std::size_t>(n));
  }

  const std::size_t header_end = response.find("\r\n\r\n");
  if (header_end == std::string::npos)
    return result;

  result.status = parse_status(response);
  result.body = response.substr(header_end + 4);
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
