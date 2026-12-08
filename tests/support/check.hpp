// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The smallest harness the cases need: named checks and one case per process.

#pragma once

#include <atomic>
#include <cstdio>
#include <functional>
#include <map>
#include <print>
#include <source_location>
#include <string_view>

namespace qvn::testing {

/// Whether every check of the running case has held.
inline std::atomic<bool> case_holds = true;

/// Records a check.
/// @param condition What must be true.
/// @param what The expectation, printed when it does not hold.
/// @param where The place of the check.
inline void check(bool condition, std::string_view what, std::source_location where = std::source_location::current())
{
    if (!condition) {
        std::println(stderr, "{}:{}: expected {}", where.file_name(), where.line(), what);
        case_holds = false;
    }
}

/// Runs the case the command line names.
/// @param argc The number of arguments of the program.
/// @param argv The arguments of the program.
/// @param cases The cases by name.
/// @return 0 when every check held, 1 when one did not, 2 for an unknown case.
inline int run_case(int argc, char* argv[], const std::map<std::string_view, std::function<void()>>& cases)
{
    const auto chosen = argc == 2 ? cases.find(argv[1]) : cases.end();
    if (chosen == cases.end()) {
        std::println(stderr, "usage: {} <case>", argv[0]);
        return 2;
    }
    chosen->second();
    return case_holds ? 0 : 1;
}

}  // namespace qvn::testing
