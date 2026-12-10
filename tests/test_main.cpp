/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "test_framework.hpp"

#include <cstdio>

namespace prn_test {
std::vector<TestCase> &registry()
{
  static std::vector<TestCase> tests;
  return tests;
}
} // namespace prn_test

int main()
{
  int passed = 0;
  for (const auto &t : prn_test::registry()) {
    std::printf("[ RUN      ] %s\n", t.name);
    t.body();
    if (prn_test::failures == 0)
      ++passed;
    std::printf("[ %s ] %s\n", prn_test::failures == 0 ? "    OK" : " FAILED", t.name);
    if (prn_test::failures != 0)
      break;
  }
  std::printf("\n%d passed\n", passed);
  return prn_test::failures == 0 ? 0 : 1;
}
