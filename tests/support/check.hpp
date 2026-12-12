// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The smallest harness the cases need: named checks and one case per process.

#pragma once

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include <print>
#include <source_location>
#include <string_view>
#include <thread>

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

/// Thrown by `require` to end the running case at the failed check.
struct CaseEnded final {};

/// Records a check and ends the case when it does not hold, for what the rest of the case cannot go on without.
/// @param condition What must be true.
/// @param what The expectation, printed when it does not hold.
/// @param where The place of the check.
/// @exception CaseEnded The condition does not hold.
inline void require(bool condition, std::string_view what, std::source_location where = std::source_location::current())
{
    check(condition, what, where);
    if (!condition) {
        throw CaseEnded{};
    }
}

/// Asks until something holds.
/// @param condition What to wait for.
/// @param within How long to wait; only a case that is failing spends it.
/// @return True once the condition holds, false when the time passes first.
[[nodiscard]] inline bool eventually(const std::function<bool()>& condition,
                                     std::chrono::milliseconds within = std::chrono::seconds(10))
{
    const auto limit = std::chrono::steady_clock::now() + within;
    constexpr unsigned yields = 64;
    for (unsigned look = 0; !condition(); ++look) {
        if (std::chrono::steady_clock::now() > limit) {
            return false;
        }
        if (look < yields) {
            std::this_thread::yield();
        }
        else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return true;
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
    try {
        chosen->second();
    } catch (const CaseEnded&) {
        // The failed check is already printed and recorded.
    }
    return case_holds ? 0 : 1;
}

}  // namespace qvn::testing
