/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/http_client.hpp"

#include <algorithm>
#include <cctype>

namespace prn {

namespace {

bool starts_with_ci(const std::string &text, const std::string &prefix)
{
  if (text.size() < prefix.size())
    return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(text[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i])))
      return false;
  }
  return true;
}

} // namespace

bool parse_http_url(const std::string &url, HttpUrl &out)
{
  const std::string http_prefix = "http://";
  const std::string https_prefix = "https://";
  const bool secure = starts_with_ci(url, https_prefix);
  const std::size_t prefix_size = secure ? https_prefix.size() : http_prefix.size();
  if (!secure && !starts_with_ci(url, http_prefix))
    return false;

  std::string rest = url.substr(prefix_size);
  std::string authority = rest;
  std::string path = "/";
  const size_t slash = rest.find('/');
  if (slash != std::string::npos) {
    authority = rest.substr(0, slash);
    path = rest.substr(slash);
  }

  HttpUrl parsed;
  parsed.secure = secure;
  if (secure)
    parsed.port = 443;
  parsed.path = path.empty() ? "/" : path;

  // userinfo: everything before the last '@' in the authority.
  const size_t at = authority.rfind('@');
  if (at != std::string::npos) {
    const std::string userinfo = authority.substr(0, at);
    authority = authority.substr(at + 1);
    const size_t colon = userinfo.find(':');
    if (colon == std::string::npos) {
      parsed.user = userinfo;
    } else {
      parsed.user = userinfo.substr(0, colon);
      parsed.password = userinfo.substr(colon + 1);
    }
  }

  const size_t colon = authority.rfind(':');
  if (colon == std::string::npos) {
    parsed.host = authority;
  } else {
    parsed.host = authority.substr(0, colon);
    const std::string port_text = authority.substr(colon + 1);
    if (!port_text.empty()) {
      if (port_text.size() > 5)
        return false;
      int port = 0;
      for (const char c : port_text) {
        if (c < '0' || c > '9')
          return false;
        port = port * 10 + (c - '0');
      }
      if (port <= 0 || port > 65535)
        return false;
      parsed.port = static_cast<std::uint16_t>(port);
    }
  }

  if (parsed.host.empty())
    return false;
  out = std::move(parsed);
  return true;
}

std::string base64_encode(const std::string &value)
{
  static const char alphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

  std::string out;
  out.reserve((value.size() + 2) / 3 * 4);
  for (size_t i = 0; i < value.size(); i += 3) {
    const unsigned char a = static_cast<unsigned char>(value[i]);
    const unsigned char b =
        i + 1 < value.size() ? static_cast<unsigned char>(value[i + 1]) : 0;
    const unsigned char c =
        i + 2 < value.size() ? static_cast<unsigned char>(value[i + 2]) : 0;

    out += alphabet[a >> 2];
    out += alphabet[((a & 0x03) << 4) | (b >> 4)];
    out += i + 1 < value.size() ? alphabet[((b & 0x0F) << 2) | (c >> 6)] : '=';
    out += i + 2 < value.size() ? alphabet[c & 0x3F] : '=';
  }
  return out;
}

} // namespace prn
