# Playing Right Now — unit tests (GPL-3.0-or-later)
#
# Plain C++ test executables registered with CTest: no external framework so
# the project builds offline with the same toolchain as the plugin.

add_executable(prn-tests
  test_main.cpp
  test_selector.cpp
  test_filter.cpp
  test_music.cpp
  test_hold.cpp
  test_json.cpp
  test_timeline.cpp
  test_browser_title.cpp
)
target_link_libraries(prn-tests PRIVATE prn-core)
if(WIN32)
  target_compile_options(prn-tests PRIVATE /utf-8)
endif()
add_test(NAME prn-unit COMMAND prn-tests)
add_test(NAME prn-locale
  COMMAND ${CMAKE_COMMAND}
    -DLOCALE_DIR=${PROJECT_SOURCE_DIR}/data/locale
    -P ${CMAKE_CURRENT_SOURCE_DIR}/check_locale.cmake
)
