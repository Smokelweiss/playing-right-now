# Playing Right Now — target helpers (GPL-3.0-or-later)
#
# Installs plugin module + data tree for the three OBS layout generations:
#   Windows 33+: ProgramData/obs-studio/plugins/<name>/<name>.dll + data/
#   Windows legacy: ProgramData/obs-studio/plugins/<name>/bin/64bit + data/
#   Linux/macOS: obs-studio/plugins (unchanged since 31.x)

include_guard(GLOBAL)

include(GNUInstallDirs)

# Windows plugin module goes next to the OBS install root: OBS looks up
# ProgramData/obs-studio/plugins/<name>/<name>.dll (new) or .../bin/64bit.
if(WIN32)
  set(_plugin_module_destination ".")
  set(_plugin_data_destination ".")
elseif(APPLE)
  set(_plugin_module_destination "obs-studio/plugins")
  set(_plugin_data_destination ".")
else()
  # OBS user plugins: plugins/<name>/bin/64bit/<name>.so + plugins/<name>/data
  set(_plugin_module_destination "${_name}/bin/64bit")
  set(_plugin_data_destination "${_name}/data")
endif()

function(set_target_properties_plugin target)
  set(options "")
  set(oneValueArgs "")
  set(multiValueArgs PROPERTIES)
  cmake_parse_arguments(PARSE_ARGV 0 _STP "${options}" "${oneValueArgs}" "${multiValueArgs}")

  target_compile_definitions(${target} PRIVATE "PRN_PLUGIN_NAME=${_name}" "PRN_PLUGIN_VERSION=${_version}")

  set_target_properties(${target} PROPERTIES
    PREFIX ""
    OUTPUT_NAME "${_name}"
    FOLDER "plugins"
  )

  if(_STP_PROPERTIES)
    set_target_properties(${target} PROPERTIES ${_STP_PROPERTIES})
  endif()

  if(APPLE)
    set(_bundle_name "${_name}.plugin")
    set(_output_directory "${CMAKE_BINARY_DIR}/rundir/${CMAKE_BUILD_TYPE}")
    set_target_properties(${target} PROPERTIES
      BUNDLE TRUE
      BUNDLE_EXTENSION "plugin"
      BUNDLE_STRUCTURE TRUE
      OUTPUT_NAME "${_bundle_name}"
      STATIC_LIBRARY_TARGET "TRUE"
      MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/macos/Info.plist.in"
      RUNTIME_OUTPUT_DIRECTORY "${_output_directory}"
      LIBRARY_OUTPUT_DIRECTORY "${_output_directory}"
    )

    set(_bundle_dir "${_output_directory}/${_bundle_name}/Contents")
    install(TARGETS ${target} LIBRARY DESTINATION "${_plugin_module_destination}")
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/data" DESTINATION "${_bundle_dir}/Resources")
    return()
  endif()

  install(TARGETS ${target}
    RUNTIME DESTINATION "${_plugin_module_destination}" COMPONENT Runtime
    LIBRARY DESTINATION "${_plugin_module_destination}" COMPONENT Runtime)
  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/data" DESTINATION "${_plugin_data_destination}" COMPONENT Runtime)
endfunction()
