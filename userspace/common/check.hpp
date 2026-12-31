// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
#pragma once
#include <cstdlib>
#include <iostream>

// Unlike assert(), stays active in Release builds.
#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond "\n";   \
            std::exit(1);                                                               \
        }                                                                               \
    } while (0)

#define CHECK_THROWS(expr)                                                              \
    do {                                                                                \
        bool threw_ = false;                                                            \
        try { (void)(expr); } catch (const std::exception&) { threw_ = true; }          \
        if (!threw_) {                                                                  \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": no throw: " #expr "\n"; \
            std::exit(1);                                                               \
        }                                                                               \
    } while (0)
