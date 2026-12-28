/*
 * Copyright (C) 2026 by the Widelands Development Team
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <https://www.gnu.org/licenses/>.
 *
 */

// TESTING ONLY - artificial crashes for testing the crash handler. Do not merge.

#ifndef WL_BASE_CRASH_TEST_H
#define WL_BASE_CRASH_TEST_H

#include <atomic>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>

#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace CrashTest {

enum class Kind : int {
    kNone = 0,
    kSegv,             // null pointer write -> SIGSEGV / EXCEPTION_ACCESS_VIOLATION
    kAbort,            // std::abort() -> SIGABRT
    kFpe,              // integer division by zero -> SIGFPE / EXCEPTION_INT_DIVIDE_BY_ZERO
    kStdException,     // uncaught std::runtime_error
    kIll,              // illegal instruction -> SIGILL / EXCEPTION_ILLEGAL_INSTRUCTION
    kUnknownException  // uncaught exception of non-std type
};

inline const char* name(Kind k) {
    switch (k) {
    case Kind::kSegv:
        return "SIGSEGV";
    case Kind::kAbort:
        return "SIGABRT";
    case Kind::kFpe:
        return "SIGFPE";
    case Kind::kStdException:
        return "std::exception";
    case Kind::kIll:
        return "SIGILL";
    case Kind::kUnknownException:
        return "unknown exception";
    case Kind::kNone:
        break;
    }
    return "none";
}

inline void trigger(Kind k) {
    std::cout << "CrashTest: triggering " << name(k) << std::endl;
    switch (k) {
    case Kind::kSegv: {
        volatile int* volatile p = nullptr;
        *p = 42;
        break;
    }
    case Kind::kAbort:
        std::abort();
    case Kind::kFpe: {
        volatile int zero = 0;
        volatile int result = 42 / zero;
        std::cout << result << std::endl;
        break;
    }
    case Kind::kStdException:
        throw std::runtime_error("CrashTest: artificial std::runtime_error");
    case Kind::kIll:
        // An undefined instruction, to raise SIGILL. __builtin_trap() raises SIGTRAP on ARM64.
#if defined(_MSC_VER)
        __ud2();
#elif defined(__aarch64__)
        asm volatile("udf #0");
#elif defined(__x86_64__) || defined(__i386__)
        asm volatile("ud2");
#else
        __builtin_trap();
#endif
        break;
    case Kind::kUnknownException:
        throw 42;  // NOLINT
    case Kind::kNone:
        break;
    }
}

// Crash requested from the UI thread, to be executed by the logic thread.
inline std::atomic<Kind> pending_logic_crash{Kind::kNone};

inline void request_logic_crash(Kind k) {
    std::cout << "CrashTest: requesting " << name(k) << " in logic thread" << std::endl;
    pending_logic_crash = k;
}

// Called from the logic thread loop.
inline void run_pending_logic_crash() {
    const Kind k = pending_logic_crash.exchange(Kind::kNone);
    if (k != Kind::kNone) {
        trigger(k);
    }
}

}  // namespace CrashTest

#endif  // end of include guard: WL_BASE_CRASH_TEST_H
