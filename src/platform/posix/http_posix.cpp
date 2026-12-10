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

HttpResult http_get(const std::string &url, int timeout_ms)
{
  HttpResult result;
  HttpUrl parsed;
  if (!parse_http_url(url, parsed))
    return result;
  if (timeout_ms <= 0)
    timeout_ms = 400;

  const int fd = bounded_connect(parsed.host, parsed.port, timeout_ms);
  if (fd < 0)
    return result;
  Socket socket(fd);
  set_timeouts(fd, timeout_ms);

  std::string request = "GET " + parsed.path + " HTTP/1.1\r\n";
  request += "Host: " + parsed.host + "\r\n";
  request += "User-Agent: PlayingRightNow/1.0\r\n";
  request += "Accept: application/json\r\n";
  request += "Connection: close\r\n";
  if (!parsed.user.empty() || !parsed.password.empty())
    request += "Authorization: Basic " +
               base64_encode(parsed.user + ":" + parsed.password) + "\r\n";
  request += "\r\n";

  if (::send(fd, request.data(), request.size(), 0) < 0)
    return result;

  std::string response;
  constexpr size_t kMaxBody = 4u * 1024u * 1024u;
  char chunk[4096];
  while (response.size() < kMaxBody) {
    const ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
    if (n <= 0)
      break;
    response.append(chunk, static_cast<size_t>(n));
  }

  const size_t header_end = response.find("\r\n\r\n");
  if (header_end == std::string::npos)
    return result;

  result.status = parse_status(response);
  result.body = response.substr(header_end + 4);
  return result;
}

} // namespace prn
