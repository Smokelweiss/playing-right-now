/*
 * Playing Right Now — browser extension native messaging host.
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Chrome/Firefox start this executable and exchange length-prefixed JSON
 * messages over stdin/stdout. The extension sends its current media session;
 * this host validates it and writes a small state file that the OBS plugin
 * polls. It never opens a socket, never reads a URL, and never stores more
 * than the fields below.
 */
#include "core/extension_state.hpp"
#include "core/json_lite.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

int64_t now_ms()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch())
      .count();
}

// Native messaging frames: 4-byte little-endian length + UTF-8 JSON.
bool read_message(std::string &out)
{
  uint8_t header[4];
  std::size_t got = 0;
  while (got < sizeof(header)) {
    const std::size_t n =
        std::fread(header + got, 1, sizeof(header) - got, stdin);
    if (n == 0)
      return false;
    got += n;
  }
  const uint32_t length = static_cast<uint32_t>(header[0]) |
                          (static_cast<uint32_t>(header[1]) << 8) |
                          (static_cast<uint32_t>(header[2]) << 16) |
                          (static_cast<uint32_t>(header[3]) << 24);
  if (length == 0 || length > 1024u * 1024u)
    return false;

  out.assign(length, '\0');
  std::size_t read = 0;
  while (read < length) {
    const std::size_t n =
        std::fread(out.data() + read, 1, length - read, stdin);
    if (n == 0)
      return false;
    read += n;
  }
  return true;
}

bool write_state(const std::string &json)
{
  const std::string path = prn::extension_state_path();
  if (path.empty())
    return false;

  std::error_code ec;
  std::filesystem::create_directories(
      std::filesystem::path(path).parent_path(), ec);

  const std::string temp = path + ".tmp";
  {
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    if (!file)
      return false;
    file.write(json.data(), static_cast<std::streamsize>(json.size()));
    if (!file)
      return false;
  }

#ifdef _WIN32
  // std::filesystem::rename does not replace an existing file on Windows.
  std::filesystem::remove(path, ec);
#endif
  std::filesystem::rename(temp, path, ec);
  return !ec;
}

std::string build_state(const prn::jsonlite::Value &message)
{
  const prn::jsonlite::Value *state = message.get("state");
  if (!state || !state->is_object())
    return "{\"status\":\"stopped\"}";

  const std::string title = state->get_string("title");
  const std::string artist = state->get_string("artist");
  if (title.empty() && artist.empty())
    return "{\"status\":\"stopped\"}";

  std::string status = state->get_string("status");
  if (status != "playing" && status != "paused")
    status = "playing";

  int64_t position = static_cast<int64_t>(state->get_number("positionMs"));
  int64_t duration = static_cast<int64_t>(state->get_number("durationMs"));
  if (position < 0)
    position = 0;
  if (duration < 0)
    duration = 0;

  // The page category is a short label ("Music", "Education", …); cap it so a
  // broken page cannot bloat the shared state file.
  std::string category = state->get_string("category");
  if (category.size() > 64)
    category.resize(64);

  std::string out = "{\"v\":1,\"status\":\"";
  out += prn::jsonlite::escape(status);
  out += "\",\"title\":\"";
  out += prn::jsonlite::escape(title);
  out += "\",\"artist\":\"";
  out += prn::jsonlite::escape(artist);
  out += "\",\"album\":\"";
  out += prn::jsonlite::escape(state->get_string("album"));
  out += "\",\"category\":\"";
  out += prn::jsonlite::escape(category);
  out += "\",\"artwork\":\"";
  out += prn::jsonlite::escape(state->get_string("artwork"));
  out += "\",\"appName\":\"";
  out += prn::jsonlite::escape(message.get_string("browser"));
  out += "\",\"appId\":\"";
  out += prn::jsonlite::escape(message.get_string("site"));
  out += "\",\"positionMs\":";
  out += std::to_string(position);
  out += ",\"durationMs\":";
  out += std::to_string(duration);
  out += ",\"updatedAtMs\":";
  out += std::to_string(now_ms());
  out += "}";
  return out;
}

} // namespace

int main()
{
  std::string message;
  while (read_message(message)) {
    prn::jsonlite::Value parsed;
    if (!prn::jsonlite::parse(message, parsed) || !parsed.is_object()) {
      write_state("{\"status\":\"stopped\"}");
      continue;
    }
    write_state(build_state(parsed));
  }

  // Browser closed or extension disconnected: clear the overlay.
  write_state("{\"status\":\"stopped\"}");
  return 0;
}
