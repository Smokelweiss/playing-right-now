# Playing Right Now (GPL-3.0-or-later)
#
# Mirrors the behaviour of obs-plugintemplate's cmake/common/bootstrap.cmake,
# but deliberately drops the tag-based `git describe` dependency: the project
# lives in a standalone repository that has no upstream tags, so CMake would
# otherwise fail with "fatal: No names found".
#
# Project identity comes from buildspec.json and can be overridden by the
# NAME / VERSION cache variables from the preset.

include_guard(GLOBAL)

set(_name "playing-right-now")
set(_version "0.1.0")
set(_display_name "Playing Right Now")
set(_author "Smokelweiss")
set(_website "https://github.com/Smokelweiss/playing-right-now")
set(_email "")

set(_buildspec_file "${CMAKE_CURRENT_SOURCE_DIR}/buildspec.json")
if(EXISTS "${_buildspec_file}")
  file(READ "${_buildspec_file}" _buildspec_data)

  string(JSON _spec_name GET "${_buildspec_data}" "name")
  if(_spec_name)
    set(_name "${_spec_name}")
  endif()

  string(JSON _spec_version GET "${_buildspec_data}" "version")
  if(_spec_version)
    set(_version "${_spec_version}")
  endif()

  string(JSON _spec_display GET "${_buildspec_data}" "displayName")
  if(_spec_display)
    set(_display_name "${_spec_display}")
  endif()

  string(JSON _spec_author GET "${_buildspec_data}" "author")
  if(_spec_author)
    set(_author "${_spec_author}")
  endif()

  string(JSON _spec_website GET "${_buildspec_data}" "website")
  if(_spec_website)
    set(_website "${_spec_website}")
  endif()

  string(JSON _spec_email ERROR_VARIABLE _spec_email_error GET "${_buildspec_data}" "email")
  if(NOT _spec_email_error)
    set(_email "${_spec_email}")
  endif()
endif()

if(DEFINED NAME AND NOT NAME STREQUAL "")
  set(_name "${NAME}")
endif()

if(DEFINED VERSION AND NOT VERSION STREQUAL "")
  set(_version "${VERSION}")
endif()

# OBS plugin naming rules: no dashes in the module name.
string(REPLACE "-" "_" _bin_name "${_name}")

set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/rundir/${CMAKE_BUILD_TYPE}/bin")

list(APPEND CMAKE_MODULE_PATH
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/external"
)
