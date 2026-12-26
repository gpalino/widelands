/*
 * Copyright (C) 2024-2026 by the Widelands Development Team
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

#include "base/backtrace_provider.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <sstream>
#include <thread>
#include <typeinfo>

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef PRINT_BACKTRACE_CPPTRACE
#include <cpptrace/cpptrace.hpp>
#elif defined(PRINT_BACKTRACE_EXECINFO)
#include <execinfo.h>
#include <unistd.h>
#endif

#include "base/macros.h"
#include "base/multithreading.h"
#include "base/time_string.h"
#include "build_info.h"
#include "logic/filesystem_constants.h"

bool BacktraceProvider::error_handling = true;
std::string BacktraceProvider::crash_dir = "./widelands_crash_report_";

#if defined(PRINT_BACKTRACE_CPPTRACE) || defined(PRINT_BACKTRACE_EXECINFO)
// Execinfo implementation taken from https://stackoverflow.com/a/77336
// Cpptrace implementation described in https://github.com/jeremy-rifkin/cpptrace

// Describes the exception that the current thread is handling, or that it threw and nobody
// caught. Returns an empty string if there is none.
static std::string describe_current_exception() {
	try {
		if (const std::exception_ptr current = std::current_exception()) {
			std::rethrow_exception(current);
		}
	} catch (const std::exception& e) {
		return std::string("Current exception (of type '") + typeid(e).name() + "'): " + e.what();
	} catch (...) {
		return "Current exception is of unknown type";
	}
	return std::string();
}

static void write_crash_report(const std::string& reason) {
	const std::string exception_description = describe_current_exception();

	std::cout << std::endl
	          << "##############################" << std::endl
	          << "FATAL ERROR: Received " << reason << std::endl;
	if (!exception_description.empty()) {
		std::cout << exception_description << std::endl;
	}
	std::cout << "Backtrace:" << std::endl;

#ifdef PRINT_BACKTRACE_CPPTRACE
	std::ostringstream stacktrace;
	cpptrace::generate_trace().print(stacktrace, false);
	std::cout << stacktrace.str();
#elif defined(PRINT_BACKTRACE_EXECINFO)
	constexpr int kMaxBacktraceSize = 256;
	void* array[kMaxBacktraceSize];
	size_t size = backtrace(array, kMaxBacktraceSize);
	backtrace_symbols_fd(array, size, STDOUT_FILENO);
#endif

	std::cout
	   << std::endl
	   << "Please report this problem to help us improve Widelands, and provide the complete output."
	   << std::endl
	   << "##############################" << std::endl;

	const std::string timestr = timestring();
	std::string filename = BacktraceProvider::get_crash_dir() + timestr;

	std::string thread_name;
	if (is_initializer_thread()) {
		filename += "_ui";
		thread_name = "UI thread";
	} else if (is_logic_thread()) {
		filename += "_logic";
		thread_name = "logic thread";
	} else {
		std::ostringstream thread_id;
		thread_id << std::this_thread::get_id();
		filename += "_";
		filename += thread_id.str();
		thread_name = "thread " + thread_id.str();
	}

	filename += kCrashExtension;

	// Mode 'b' is suitable on Windows platforms, to prevent pollution with '\r' characters
	// in CrashReportWindow::CrashReportWindow()
	FILE* file = fopen(filename.c_str(), "w+b");
	if (file == nullptr) {
		std::cout << "The crash report could not be saved to file " << filename << std::endl
		          << std::endl;
	} else {
		fprintf /* NOLINT codecheck */ (
		   file, "Crash report for Widelands %s %s at %s, %s\n", build_ver_details().c_str(),
		   thread_name.c_str(), timestr.c_str(), reason.c_str());
		if (!exception_description.empty()) {
			fprintf /* NOLINT codecheck */ (file, "%s\n", exception_description.c_str());
		}
		fputs("\n**** BEGIN BACKTRACE ****\n", file);
#ifdef PRINT_BACKTRACE_CPPTRACE
		fputs(stacktrace.str().c_str(), file);
#elif defined(PRINT_BACKTRACE_EXECINFO)
		fflush(file);
		backtrace_symbols_fd(array, size, fileno(file));
		fflush(file);
#endif
		fputs("**** END BACKTRACE ****\n", file);

		fclose(file);
		std::cout << "The crash report was also saved to " << filename << std::endl << std::endl;
	}
}

static void segfault_handler(const int sig) {
#ifdef _WIN32
	// Windows has no SA_RESETHAND, restore default handling manually
	signal(sig, SIG_DFL);
#endif
	write_crash_report("signal " + BacktraceProvider::get_signal_description(sig));

	// Do not run atexit handlers or static destructors on a possibly corrupted state.
	// Re-raise with default action to keep core dumps, OS crash reporters and exit status.
	signal(sig, SIG_DFL);
	raise(sig);
	std::_Exit(128 + sig);
}

// Install the crash handler as one-shot handler: a crash inside the handler itself
// must not re-enter it (endless recursion or deadlock).
static void install_crash_handler(const int sig) {
#ifdef _WIN32
	signal(sig, segfault_handler);
#else
	struct sigaction action = {};
	// glibc defines sa_handler as a macro that expands to an expression containing its own name
	CLANG_DIAG_OFF("-Wdisabled-macro-expansion")
	action.sa_handler = segfault_handler;
	CLANG_DIAG_ON("-Wdisabled-macro-expansion")
	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESETHAND | SA_NODEFER;
	sigaction(sig, &action, nullptr);
#endif
}

#ifdef _WIN32
// Hardware exceptions (access violation, division by zero, ...) are reported from the
// process-wide unhandled exception filter. The CRT could map some of them to signals, but it
// keeps the SIGSEGV, SIGILL and SIGFPE handlers per thread.
static LPTOP_LEVEL_EXCEPTION_FILTER previous_exception_filter = nullptr;

static LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* info) {
	const DWORD code = info->ExceptionRecord->ExceptionCode;

	// An uncaught C++ exception is not a crash yet. The filter of the C++ runtime turns it
	// into std::terminate(), which reports the exception and raises SIGABRT.
	// MSVC throws C++ exceptions with this code, see
	// https://devblogs.microsoft.com/oldnewthing/20100730-00/?p=13273
	constexpr DWORD kMsvcCxxException = 0xE06D7363;
	// GCC and Clang use STATUS_GCC_THROW and its variants, which differ in the masked bits,
	// see libgcc/unwind-seh.c in GCC and libunwind/src/Unwind-seh.cpp in LLVM. The test is
	// the same as in mingw-w64-crt/crt/crtexe.c of mingw-w64.
	constexpr DWORD kGccCxxException = 0x20474343;
	constexpr DWORD kGccCxxExceptionMask = 0x20FFFFFF;
	if (code == kMsvcCxxException || (code & kGccCxxExceptionMask) == kGccCxxException) {
		return previous_exception_filter != nullptr ? previous_exception_filter(info) :
		                                              EXCEPTION_CONTINUE_SEARCH;
	}

	// A crash inside the crash handler must not re-enter it.
	static thread_local bool handler_entered = false;
	if (!handler_entered) {
		handler_entered = true;
		std::ostringstream reason;
		reason << "exception 0x" << std::hex << std::uppercase << code;
		write_crash_report(reason.str());
	}

	// The system ends the process now. Crash dumps and debuggers that are configured for
	// unhandled exceptions still get their chance.
	return EXCEPTION_CONTINUE_SEARCH;
}
#endif  // _WIN32
#endif  // PRINT_BACKTRACE_CPPTRACE || PRINT_BACKTRACE_EXECINFO

BacktraceProvider::AbortHandlerGuard::AbortHandlerGuard(void (*handler)(int)) {
	signal(SIGABRT, handler);
}

BacktraceProvider::AbortHandlerGuard::~AbortHandlerGuard() {
#if defined(PRINT_BACKTRACE_CPPTRACE) || defined(PRINT_BACKTRACE_EXECINFO)
	if (error_handling) {
		install_crash_handler(SIGABRT);
	} else {
		signal(SIGABRT, SIG_DFL);
	}
#else
	signal(SIGABRT, SIG_DFL);
#endif
}

bool BacktraceProvider::parse_error_handling(int argc, char* argv[]) {
	// This is simplified argument parsing, which we need before
	// WLApplication::parse_commandline().
	const std::string arg("--no-error-handling");
	for (int i = 1; i < argc; ++i) {
		if (arg == argv[i]) {
			error_handling = false;
			break;
		}
	}
	return error_handling;
}

// Reports an exception that nobody caught. The stack of the throwing thread is not unwound
// when this is called, so abort() lets the crash handler, a debugger or a core dump show
// where the exception was thrown.
[[noreturn]] static void handle_uncaught_exception() {
	if (const std::exception_ptr uncaught = std::current_exception()) {
		try {
			std::rethrow_exception(uncaught);
		} catch (const std::exception& e) {
			std::cerr << "\nUncaught exception (of type '" << typeid(e).name()
			          << "')!\nThe exception said: " << e.what();
		} catch (...) {
			std::cerr << "\nUncaught exception of unknown type!";
		}
		std::cerr << "\n\nThis should not happen. Please file a bug report on version "
		          << build_ver_details() << ".\n"
		          << "and remember to specify your operating system.\n\n"
		          << std::flush;
	}
	std::abort();
}

void BacktraceProvider::register_signal_handler() {
	if (!error_handling) {
		return;
	}
	std::set_terminate(handle_uncaught_exception);
#if defined(PRINT_BACKTRACE_CPPTRACE) || defined(PRINT_BACKTRACE_EXECINFO)
#ifdef _WIN32
	install_crash_handler(SIGABRT);
#ifdef _MSC_VER
	// The debug runtime shows the "abort() has been called" dialog before it raises SIGABRT,
	// and choosing Abort there ends the program without a crash report.
	_set_abort_behavior(0, _WRITE_ABORT_MSG);
#endif
	previous_exception_filter = SetUnhandledExceptionFilter(unhandled_exception_filter);
#else
	for (int s : {SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGSEGV}) {
		install_crash_handler(s);
	}
#endif
#endif  // PRINT_BACKTRACE_CPPTRACE || PRINT_BACKTRACE_EXECINFO
}

std::string BacktraceProvider::get_signal_description(int sig) {
	std::ostringstream s;

#ifdef _WIN32
	s << sig;
#else
	s << sig << " (" << strsignal(sig) << ")";
#endif

	return s.str();
}

void BacktraceProvider::set_crash_dir(const std::string& homedir) {
	crash_dir = homedir + "/" + kCrashDir + "/";
}

const std::string& BacktraceProvider::get_crash_dir() {
	return crash_dir;
}
