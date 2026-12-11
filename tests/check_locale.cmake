# Guard: OBS's text_lookup truncates an unquoted locale value at the first
# whitespace, so every value containing spaces must be wrapped in double quotes.
#
#   cmake -DLOCALE_DIR=<repo>/data/locale -P tests/check_locale.cmake

if(NOT DEFINED LOCALE_DIR)
  message(FATAL_ERROR "LOCALE_DIR is not set")
endif()

file(GLOB locale_files "${LOCALE_DIR}/*.ini")
if(NOT locale_files)
  message(FATAL_ERROR "no locale files found in ${LOCALE_DIR}")
endif()

set(failed FALSE)
foreach(file IN LISTS locale_files)
  file(STRINGS "${file}" lines ENCODING UTF-8)
  set(line_no 0)
  foreach(line IN LISTS lines)
    math(EXPR line_no "${line_no} + 1")
    if(line MATCHES "^[ \t]*#")
      continue()
    endif()
    if(line MATCHES "^[^=]*=[^\"]")
      string(REGEX REPLACE "^[^=]*=" "" value "${line}")
      if(value MATCHES "[ \t]")
        message(SEND_ERROR "${file}:${line_no}: value with spaces must be quoted: ${line}")
        set(failed TRUE)
      endif()
    endif()
  endforeach()
endforeach()

if(failed)
  message(FATAL_ERROR "locale values containing spaces must be wrapped in double quotes")
endif()
