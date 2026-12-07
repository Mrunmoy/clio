// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// POSIX capture adapter (hosted target clio_crash_posix). Lets the crash format, store and text
// output be exercised on Linux with real signals.
//
// install_handlers() installs SA_SIGINFO | SA_ONSTACK handlers for SIGSEGV, SIGBUS, SIGILL,
// SIGFPE, SIGTRAP and SIGABRT and registers `altstack` for the calling thread (sigaltstack is
// per thread). The handler is async-signal-safe: it decodes siginfo/ucontext, calls
// handle_fault() with the installed capture_config, then (unless on_crash returned true) restores
// the default disposition and re-raises the signal so the process still terminates with it and
// produces a core dump where enabled.

#pragma once

#include "clio/core/types.hpp"
#include "clio/crash/capture.hpp"
#include "clio/crash/output.hpp"

#include <cstddef>
#include <signal.h>

namespace clio::crash::posix
{

status install_handlers(void* altstack, std::size_t size) noexcept;
void uninstall_handlers() noexcept;

// Fills `out` from a signal: arch, kind = posix_signal, registers (x86_64 / AArch64 Linux),
// status ids signo/code/errno (+ trapno/err on x86_64), si_addr for SIGSEGV/SIGBUS.
void decode_signal(int sig, const siginfo_t* info, const void* ucontext,
                   fault_report& out) noexcept;

// Buffered write(2) sink usable as emergency_output (async-signal-safe).
struct fd_sink
{
    int fd = 2;
    std::size_t used = 0;
    char buf[256];
};
[[nodiscard]] emergency_output fd_output(fd_sink& sink) noexcept;

} // namespace clio::crash::posix
