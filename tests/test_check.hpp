/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <cstdio>
#include <cstdlib>

#define TEST_CHECK(expr)                                                                                               \
  do {                                                                                                                 \
    if (const bool bsdbluezd_ok_ = static_cast<bool>(expr); !bsdbluezd_ok_) {                                          \
      std::fprintf(stderr, "TEST_CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #expr);                             \
      std::abort();                                                                                                    \
    }                                                                                                                  \
  } while (false)
