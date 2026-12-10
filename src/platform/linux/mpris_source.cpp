/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Linux detection backend: MPRIS 2 over D-Bus.
 *
 * Every modern Linux player (Spotify, VLC, mpv, Firefox/Chromium media, KDE
 * Plasma browsers, Rhythmbox, ...) publishes itself on the session bus as
 * org.mpris.MediaPlayer2.<name>. Polling all players and scoring them is what
 * gives automatic detection without asking the user to pick a player.
 *
 * The D-Bus calls are synchronous and run on the plugin's polling thread, never
 * on the OBS render/UI thread. Timeouts are short so a hung player cannot stall
 * the overlay indefinitely.
 */
#include "platform_interface.hpp"

#include <gio/gio.h>

#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace prn {

namespace {

constexpr const char *kMprisPrefix = "org.mpris.MediaPlayer2.";
constexpr const char *kPlayerPath = "/org/mpris/MediaPlayer2";
constexpr const char *kPlayerInterface = "org.mpris.MediaPlayer2.Player";
constexpr const char *kRootInterface = "org.mpris.MediaPlayer2";
constexpr int kCallTimeoutMs = 300;

PlaybackStatus map_status(const char *status)
{
  if (!status)
    return PlaybackStatus::Unknown;
  if (std::strcmp(status, "Playing") == 0)
    return PlaybackStatus::Playing;
  if (std::strcmp(status, "Paused") == 0)
    return PlaybackStatus::Paused;
  if (std::strcmp(status, "Stopped") == 0)
    return PlaybackStatus::Stopped;
  return PlaybackStatus::Unknown;
}

int64_t microseconds_to_ms(int64_t us)
{
  if (us <= 0)
    return 0;
  return us / 1000;
}

class MprisService final : public DetectionService {
 public:
  MprisService() = default;
  ~MprisService() override { stop(); }

  bool start() override
  {
    if (bus_)
      return true;
    GError *error = nullptr;
    bus_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!bus_) {
      if (error)
        g_error_free(error);
      return false;
    }
    return true;
  }

  void stop() override
  {
    if (bus_) {
      g_object_unref(bus_);
      bus_ = nullptr;
    }
    identities_.clear();
    failed_buses_.clear();
  }

  std::vector<NowPlayingState> poll(int64_t now_ms) override
  {
    std::vector<NowPlayingState> states;
    if (!bus_)
      return states;

    for (const auto &bus_name : list_players()) {
      if (failed_reads_[bus_name] >= 3)
        continue;
      NowPlayingState st;
      if (read_player(bus_name, now_ms, st)) {
        failed_reads_.erase(bus_name);
        if (st.valid)
          states.push_back(std::move(st));
      } else {
        ++failed_reads_[bus_name];
      }
    }
    return states;
  }

  const char *backend_name() const override { return "Linux MPRIS"; }

 private:
  GDBusConnection *bus_{nullptr};
  std::map<std::string, std::string> identities_;
  std::map<std::string, int> failed_reads_;
  std::vector<std::string> list_players()
  {
    std::vector<std::string> players;
    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "ListNames", nullptr, G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs,
        nullptr, &error);
    if (!reply) {
      if (error)
        g_error_free(error);
      return players;
    }

    GVariant *names = g_variant_get_child_value(reply, 0);
    gchar **list = nullptr;
    g_variant_get(names, "^as", &list);
    for (gchar **it = list; it && *it; ++it) {
      if (g_str_has_prefix(*it, kMprisPrefix) && std::strlen(*it) > std::strlen(kMprisPrefix))
        players.emplace_back(*it);
    }
    g_free(list);
    g_variant_unref(names);
    g_variant_unref(reply);

    return players;
  }

  std::string player_identity(const std::string &bus_name)
  {
    const auto cached = identities_.find(bus_name);
    if (cached != identities_.end())
      return cached->second;

    std::string identity;
    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        bus_name.c_str(), kPlayerPath, "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", kRootInterface, "Identity"), G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, &error);
    if (reply) {
      GVariant *value = g_variant_get_child_value(reply, 0);
      GVariant *unwrapped = g_variant_get_variant(value);
      if (g_variant_is_of_type(unwrapped, G_VARIANT_TYPE_STRING))
        identity = g_variant_get_string(unwrapped, nullptr);
      g_variant_unref(unwrapped);
      g_variant_unref(value);
      g_variant_unref(reply);
    } else if (error) {
      g_error_free(error);
    }

    identities_[bus_name] = identity;
    return identity;
  }

  int player_pid(const std::string &bus_name)
  {
    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "GetConnectionUnixProcessID", g_variant_new("(s)", bus_name.c_str()),
        G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, &error);
    if (!reply) {
      if (error)
        g_error_free(error);
      return 0;
    }
    uint32_t pid = 0;
    g_variant_get(reply, "(u)", &pid);
    g_variant_unref(reply);
    return static_cast<int>(pid);
  }

  bool read_player(const std::string &bus_name, int64_t now_ms, NowPlayingState &st)
  {
    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        bus_name.c_str(), kPlayerPath, "org.freedesktop.DBus.Properties", "GetAll",
        g_variant_new("(s)", kPlayerInterface), G_VARIANT_TYPE("(a{sv})"),
        G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, &error);
    if (!reply) {
      if (error)
        g_error_free(error);
      return false;
    }

    GVariant *props = g_variant_get_child_value(reply, 0);

    const char *status = nullptr;
    if (g_variant_lookup(props, "PlaybackStatus", "&s", &status))
      st.status = map_status(status);

    int64_t position_us = 0;
    if (g_variant_lookup(props, "Position", "x", &position_us))
      st.position_ms = microseconds_to_ms(position_us);

    double rate = 1.0;
    if (g_variant_lookup(props, "Rate", "d", &rate))
      st.rate = rate;

    GVariant *metadata = nullptr;
    if (g_variant_lookup(props, "Metadata", "@a{sv}", &metadata)) {
      const char *title = nullptr;
      const char *album = nullptr;
      const char *art = nullptr;
      if (g_variant_lookup(metadata, "xesam:title", "&s", &title))
        st.title = title ? title : "";
      if (g_variant_lookup(metadata, "xesam:album", "&s", &album))
        st.album = album ? album : "";
      if (g_variant_lookup(metadata, "mpris:artUrl", "&s", &art))
        st.artwork_uri = art ? art : "";

      gchar **artists = nullptr;
      if (g_variant_lookup(metadata, "xesam:artist", "^as", &artists)) {
        for (gchar **it = artists; it && *it; ++it) {
          if (!st.artist.empty())
            st.artist += ", ";
          st.artist += *it;
        }
        g_free(artists);
      }

      gchar **album_artists = nullptr;
      if (g_variant_lookup(metadata, "xesam:albumArtist", "^as", &album_artists)) {
        for (gchar **it = album_artists; it && *it; ++it) {
          if (!st.album_artist.empty())
            st.album_artist += ", ";
          st.album_artist += *it;
        }
        g_free(album_artists);
      }

      int64_t length_us = 0;
      if (g_variant_lookup(metadata, "mpris:length", "x", &length_us))
        st.duration_ms = microseconds_to_ms(length_us);

      int32_t track = 0;
      if (g_variant_lookup(metadata, "xesam:trackNumber", "i", &track))
        st.track_number = track;

      gchar **genres = nullptr;
      if (g_variant_lookup(metadata, "xesam:genre", "^as", &genres)) {
        if (genres && genres[0])
          st.genre = genres[0];
        g_free(genres);
      }

      g_variant_unref(metadata);
    }

    if (st.title.empty() && st.artist.empty()) {
      g_variant_unref(props);
      g_variant_unref(reply);
      return true; // known player without metadata; not an error
    }

    st.valid = true;
    st.kind = SourceKind::Mpris;
    st.source_id = "mpris:" + bus_name.substr(std::strlen(kMprisPrefix));
    st.app_id = bus_name.substr(std::strlen(kMprisPrefix));
    st.app_name = player_identity(bus_name);
    if (st.app_name.empty())
      st.app_name = st.app_id;
    st.pid = player_pid(bus_name);
    st.updated_at_ms = now_ms;
    st.confidence = 1.0;

    g_variant_unref(props);
    g_variant_unref(reply);
    return true;
  }
};

} // namespace

std::unique_ptr<DetectionService> create_detection_service()
{
  return std::make_unique<MprisService>();
}

} // namespace prn
