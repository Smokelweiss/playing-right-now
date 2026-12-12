/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#pragma once

#include <cstdint>
#include <string>

namespace prn {

enum class PlaybackStatus { Unknown, Playing, Paused, Stopped };

enum class SourceKind { Smtc, Mpris, AppleMediaRemote, HttpAdapter, Extension };

// Everything the overlay may need. Mirrors the JSON contract documented in
// docs/STATE.md; keep both in sync.
struct NowPlayingState {
  bool valid{false};
  int32_t revision{0};

  std::string source_id;   // stable id, e.g. "smtc:Spotify.exe"
  SourceKind kind{SourceKind::Smtc};
  std::string app_id;      // raw identifier supplied by the platform
  std::string app_name;    // human readable
  int32_t pid{0};
  int32_t audio_level{0};  // 0..100, platform best effort

  std::string title;
  std::string artist;
  std::string album;
  std::string album_artist;
  // Genre reported by the platform, or the page category reported by the
  // browser extension (used to tell music from ordinary videos).
  std::string genre;
  // Media type reported by the platform ("music", "video", "image"), empty
  // when the platform does not know. Letting the OS classify the session is
  // the most reliable way to tell a song from a video on plain youtube.com.
  std::string media_type;
  // Page hostname reported by the browser extension, also carried over onto
  // the matching SMTC session so classification survives deduplication.
  std::string web_host;
  int32_t track_number{0};
  int32_t track_count{0};

  // Artwork, already encoded as a data URI ("data:image/jpeg;base64,..").
  std::string artwork_uri;
  int32_t artwork_width{0};
  int32_t artwork_height{0};

  PlaybackStatus status{PlaybackStatus::Unknown};
  int64_t position_ms{0};
  int64_t duration_ms{0};
  double rate{1.0};
  bool can_seek{true};

  int64_t updated_at_ms{0};
  double confidence{0.0};

  bool has_media() const { return !title.empty() || !artist.empty(); }
};

// Human readable status, used by the CLI and the JSON contract.
const char *status_to_string(PlaybackStatus status);
PlaybackStatus status_from_string(const std::string &value);

const char *kind_to_string(SourceKind kind);

} // namespace prn
