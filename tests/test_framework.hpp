/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Minimal test harness: PRN_CHECK registers a function; main runs all of them
 * and reports failures.
 */
#pragma once

#include <cstdio>
#include <functional>
#include <vector>

namespace prn_test {

struct TestCase {
  const char *name;
  std::function<void()> body;
};

std::vector<TestCase> &registry();

struct Registrar {
  Registrar(const char *name, std::function<void()> body) { registry().push_back({name, std::move(body)}); }
};

#define PRN_TEST(Name)                                                       \
  static void Name();                                                        \
  static ::prn_test::Registrar prn_reg_##Name(#Name, Name);                  \
  static void Name()

#define PRN_CHECK(cond)                                                      \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::printf("  FAILED: %s (%s:%d)\n", #cond, __FILE__, __LINE__);      \
      ++::prn_test::failures;                                                \
    }                                                                        \
  } while (0)

inline int failures = 0;

} // namespace prn_test
