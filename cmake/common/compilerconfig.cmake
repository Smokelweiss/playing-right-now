# Playing Right Now — compiler configuration (GPL-3.0-or-later)

include_guard(GLOBAL)

if(MSVC)
  # Each flag needs its own generator expression: a semicolon list inside a
  # single genex collapses into one quoted argument and cl rejects it.
  add_compile_options(/W3)
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/permissive->")
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>")
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
endif()
