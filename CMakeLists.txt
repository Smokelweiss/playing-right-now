# Playing Right Now (GPL-3.0-or-later)
#
# Modern OBS plugin (OBS Studio 33+). The plugin is a self-contained MODULE
# that talks only to libobs; no obs-frontend-api, no Qt.

cmake_minimum_required(VERSION 3.28)

# OBS development files (libobs headers + libobs.lib). Point to the local OBS
# installation; CI passes the obs-deps prefix instead.
if(NOT DEFINED OBS_PLUGIN_DEPS_PATH)
  if(WIN32 AND EXISTS "C:/Program Files/obs-studio/lib/x64/libobs.lib")
    set(OBS_PLUGIN_DEPS_PATH "C:/Program Files/obs-studio" CACHE PATH "Path to the OBS plugin dependencies")
  endif()
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

# Languages must be declared with LANGUAGES before VERSION (CMake 4 strictness);
# bootstrap_targets pulls in GNUInstallDirs, which needs an enabled language.
project(${_name} VERSION ${_version} LANGUAGES CXX)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap_targets.cmake")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" OFF)
option(ENABLE_QT "Use Qt functionality" OFF)
option(ENABLE_WIN_SMTC "Windows SMTC/Core Audio detection backend" ON)
option(BUILD_OBS_PLUGIN "Build the OBS plugin module (requires libobs)" ON)

include(compilerconfig)

# ----------------------------------------------------------------------------
# libobs (only needed for the plugin module; the CLI and tests build without it)
# ----------------------------------------------------------------------------
if(BUILD_OBS_PLUGIN)
  find_package(libobs REQUIRED)
endif()

# ----------------------------------------------------------------------------
# Platform detection backend and the platform HTTP implementation
# ----------------------------------------------------------------------------
set(_platform_sources "")
set(_http_sources "")
set(_lookup_process_sources "")
if(WIN32)
  set(_http_sources src/platform/win/http_win.cpp)
  set(_lookup_process_sources src/platform/win/lookup_process.cpp)
  if(ENABLE_WIN_SMTC)
    set(_platform_sources
      src/platform/win/smtc_source.cpp
      src/platform/win/core_audio.cpp
    )
  endif()
elseif(APPLE)
  set(_http_sources src/platform/posix/http_posix.cpp)
  set(_lookup_process_sources src/platform/posix/lookup_process.cpp)
  set(_platform_sources
    src/platform/macos/macos_source.cpp
  )
elseif(UNIX)
  set(_http_sources src/platform/posix/http_posix.cpp)
  set(_lookup_process_sources src/platform/posix/lookup_process.cpp)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
  set(_platform_sources
    src/platform/linux/mpris_source.cpp
  )
endif()

# ----------------------------------------------------------------------------
# prn-core: platform independent state + selector + the shared HTTP client.
# The HTTP client has one platform implementation; it lives here because the
# YouTube lookup (used by the plugin, the CLI and the tests) calls it.
# ----------------------------------------------------------------------------
add_library(prn-core STATIC
  src/core/nowplaying_state.cpp
  src/core/selector.cpp
  src/core/filter.cpp
  src/core/music_filter.cpp
  src/core/overlay_hold.cpp
  src/core/youtube_music.cpp
  src/core/track_text.cpp
  src/core/timeline.cpp
  src/core/json_lite.cpp
  src/core/http_client.cpp
  src/core/lookup_process.cpp
  ${_http_sources}
  ${_lookup_process_sources}
  src/core/adapters.cpp
  src/core/browser_title.cpp
  src/core/extension_state.cpp
  src/core/version.cpp
)
target_include_directories(prn-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(prn-core PUBLIC "PRN_VERSION=\"${_version}\"")
if(WIN32)
  target_compile_options(prn-core PUBLIC /utf-8)
  target_link_libraries(prn-core PUBLIC winhttp ws2_32 user32)
endif()


# ----------------------------------------------------------------------------
# Plugin module
# ----------------------------------------------------------------------------
if(BUILD_OBS_PLUGIN)
add_library(${CMAKE_PROJECT_NAME} MODULE
  src/obs/plugin-main.cpp
  src/obs/nowplaying_source.cpp
  ${_platform_sources}
)

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs prn-core)

if(WIN32)
  target_compile_options(${CMAKE_PROJECT_NAME} PRIVATE /utf-8)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE windowsapp ole32 oleaut32 uuid winhttp shell32 user32)
  set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES CXX_STANDARD 20)
endif()

if(APPLE)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE "-framework Foundation" "-framework CoreAudio" "-framework AudioToolbox")
endif()
if(UNIX AND NOT APPLE)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE PkgConfig::GIO)
endif()

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})
endif()

# ----------------------------------------------------------------------------
# CLI: headless verification of the detection layer
# ----------------------------------------------------------------------------
add_executable(prn-cli
  src/cli/main.cpp
  ${_platform_sources}
)
target_link_libraries(prn-cli PRIVATE prn-core)
if(WIN32)
  target_compile_options(prn-cli PRIVATE /utf-8)
  target_link_libraries(prn-cli PRIVATE windowsapp ole32 oleaut32 uuid winhttp shell32 user32)
endif()
if(APPLE)
  target_link_libraries(prn-cli PRIVATE "-framework Foundation" "-framework CoreAudio" "-framework AudioToolbox")
endif()
if(UNIX AND NOT APPLE)
  target_link_libraries(prn-cli PRIVATE PkgConfig::GIO)
endif()
set_target_properties(prn-cli PROPERTIES OUTPUT_NAME ${_name}-cli)

# ----------------------------------------------------------------------------
# Native messaging host for the optional browser extension. The extension
# writes a state file that the plugin polls; the host is a tiny stdio process.
# ----------------------------------------------------------------------------
add_executable(prn-extension-host extension/host/main.cpp)
target_link_libraries(prn-extension-host PRIVATE prn-core)
if(WIN32)
  target_compile_options(prn-extension-host PRIVATE /utf-8)
endif()
set_target_properties(prn-extension-host PROPERTIES
  OUTPUT_NAME "${_name}-host"
  CXX_STANDARD 20)

if(WIN32)
  set(_host_destination ".")
elseif(APPLE)
  set(_host_destination "playing-right-now.plugin/Contents/MacOS")
else()
  set(_host_destination "${_name}/host")
endif()
install(TARGETS prn-extension-host RUNTIME DESTINATION "${_host_destination}" COMPONENT Runtime)

# ----------------------------------------------------------------------------
# Lookup helper. Windows VPN clients keep single applications off the tunnel by
# image path; obs64.exe is often excluded so streaming stays direct, which also
# takes away the DNS and route the browser uses for YouTube. This helper has
# its own path, so the plugin delegates the lookup to it and reads the verdict.
# ----------------------------------------------------------------------------
add_executable(prn-lookup src/lookup/main.cpp)
target_link_libraries(prn-lookup PRIVATE prn-core)
if(WIN32)
  target_compile_options(prn-lookup PRIVATE /utf-8)
endif()
set_target_properties(prn-lookup PROPERTIES
  OUTPUT_NAME "${_name}-lookup"
  CXX_STANDARD 20)
install(TARGETS prn-lookup RUNTIME DESTINATION "${_host_destination}" COMPONENT Runtime)

# ----------------------------------------------------------------------------
# Tests
# ----------------------------------------------------------------------------
enable_testing()
add_subdirectory(tests)
