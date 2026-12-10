include_guard(GLOBAL)

find_path(
  libobs_INCLUDE_DIR
  NAMES obs.h
  HINTS
    "$ENV{obs_install}"
    "${OBS_PLUGIN_DEPS_PATH}"
    "$ENV{OBS_PLUGIN_DEPS_PATH}"
    "${CMAKE_PREFIX_PATH}"
  PATH_SUFFIXES
    "core/libobs"
    "include/libobs"
    "obs-studio/libobs"
    "libobs"
    "include"
    "core"
)

find_library(
  obs_lib
  NAMES obs libobs
  HINTS
    "$ENV{obs_install}"
    "${OBS_PLUGIN_DEPS_PATH}"
    "$ENV{OBS_PLUGIN_DEPS_PATH}"
    "${CMAKE_PREFIX_PATH}"
  PATH_SUFFIXES
    "bin/64bit"
    "lib/x64"
    "bin/64bit"
    "lib"
    "lib64"
)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(libobs REQUIRED_VARS obs_lib libobs_INCLUDE_DIR)

if(libobs_FOUND)
  if(NOT TARGET OBS::libobs)
    add_library(OBS::libobs SHARED IMPORTED)
    set_target_properties(OBS::libobs PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${libobs_INCLUDE_DIR}"
      INTERFACE_LINK_LIBRARIES ""
    )

    if(WIN32)
      # On Windows the resolved library is an import library (obs.lib), which
      # CMake expects via IMPORTED_IMPLIB; IMPORTED_LOCATION must point at the
      # runtime DLL or the generator refuses to configure.
      get_filename_component(_obs_lib_dir "${obs_lib}" DIRECTORY)
      find_file(
        obs_dll
        NAMES obs.dll
        HINTS "${_obs_lib_dir}" "$ENV{obs_install}" "${OBS_PLUGIN_DEPS_PATH}" "${CMAKE_PREFIX_PATH}"
        PATH_SUFFIXES "bin/64bit" "bin" "."
      )
      set_target_properties(OBS::libobs PROPERTIES IMPORTED_IMPLIB "${obs_lib}")
      if(obs_dll)
        set_target_properties(OBS::libobs PROPERTIES IMPORTED_LOCATION "${obs_dll}")
      else()
        # Link-only usage: libobs symbols are resolved against the import
        # library, so the DLL location is optional.
        set_target_properties(OBS::libobs PROPERTIES IMPORTED_LOCATION "${obs_lib}")
      endif()
    else()
      set_target_properties(OBS::libobs PROPERTIES IMPORTED_LOCATION "${obs_lib}")
    endif()
  endif()
endif()
