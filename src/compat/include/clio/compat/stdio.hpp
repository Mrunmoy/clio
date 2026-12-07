// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// stdio bridge: routes bytes written to stdout (fd 1) and stderr (fd 2) into Clio text records
// (kind text, module "stdio", level info for stdout and error for stderr; levels configurable).
//
// Integration (docs/COMPATIBILITY.md):
// - newlib (arm-none-eabi, nano.specs or full): this library defines `_write`, which newlib's
//   printf / puts / putchar / fprintf(stdout|stderr) and libstdc++'s std::cout / std::clog /
//   std::cerr all reach. The hook lives in the same object as stdio_configure(), so calling
//   stdio_configure() (required) guarantees it is linked in preference to libnosys' _write.
// - picolibc: this library defines `stdout` and `stderr` as FDEV_SETUP_STREAM streams whose put
//   function feeds stdio_write(). The application provides `stdin` if it reads.
// - glibc and other hosted libraries have no such hook; stdio_write() can still be called
//   directly (that is how the host tests exercise the hook logic).
//
// Lines are assembled in a bounded per-stream buffer (CLIO_COMPAT_STDIO_LINE bytes) and emitted
// at '\n'; longer lines are emitted in pieces. Text beyond the record limit is truncated by the
// logger (flagged). stdio_flush() emits pending partial lines.
//
// Recursion and feedback: a write that arrives while the same stream is already being assembled
// (re-entry from the logger path, or a concurrent writer on another thread) is not queued behind
// the lock: its bytes go out immediately as their own record, so nothing blocks or recurses. A
// sink that prints to stdout would feed its own output back into the log; such sinks must write
// through a raw writer instead, or run inside a stdio_bypass scope, during which stdout/stderr
// bytes go to stdio_config::raw_write (or are discarded) instead of the logger. A bypass is
// process-wide: while one is active, writes from every thread bypass Clio.
//
// Cost and context: stdio_write() itself never allocates and never blocks (bounded copy, one
// emit per line). Formatted stdio in front of it is neither allocation-free nor ISR-safe:
// newlib's printf family may call malloc (stdout buffer on first use, _dtoa for floating point)
// and takes the reent lock; do not use printf from ISRs or fault handlers.

#pragma once

#include "clio/core/types.hpp"

#include <cstdint>

#ifndef CLIO_COMPAT_STDIO_LINE
#define CLIO_COMPAT_STDIO_LINE 160
#endif

namespace clio::log
{
class logger;
}

namespace clio::compat
{

enum class stdio_mode : std::uint8_t
{
    // No logger and no raw output: report the bytes as written so printf keeps working.
    discard_and_succeed = 0,
    // No logger and no raw output: return -1 with errno = EIO (newlib then sets the stream error
    // flag, so ferror(stdout) reports it).
    report_error = 1,
};

struct stdio_config
{
    log::logger* logger = nullptr; // nullptr: the process-wide log::installed() logger
    stdio_mode mode = stdio_mode::discard_and_succeed;
    level out_level = level::info;
    level err_level = level::error;
    // Raw console used inside stdio_bypass scopes and when no logger is available. Returns the
    // byte count written or -1. Optional.
    int (*raw_write)(void* ctx, int fd, const char* buf, int len) noexcept = nullptr;
    void* raw_ctx = nullptr;
    // Descriptors other than 1 and 2 (files on a filesystem). nullptr: -1 / EBADF.
    int (*other_fd)(void* ctx, int fd, const char* buf, int len) noexcept = nullptr;
    void* other_ctx = nullptr;
};

struct stdio_stats
{
    std::uint32_t records = 0;   // text records emitted
    std::uint32_t fragments = 0; // writes emitted unassembled because the stream was busy
    std::uint32_t bypassed = 0;  // bytes sent to raw_write (bypass scope or no logger)
    std::uint32_t discarded = 0; // bytes dropped (no logger, no raw output, or emit failure)
};

// Call before the first stdout/stderr write; not synchronised with concurrent writers.
void stdio_configure(const stdio_config& cfg) noexcept;

// The hook body: what _write(fd, buf, len) does. Returns len, or -1 with errno set.
int stdio_write(int fd, const char* buf, int len) noexcept;

// Emits pending partial lines of stdout and stderr.
void stdio_flush() noexcept;

[[nodiscard]] stdio_stats stdio_statistics() noexcept;
// Test support: clears statistics and pending line state.
void stdio_reset() noexcept;

class stdio_bypass
{
public:
    stdio_bypass() noexcept;
    ~stdio_bypass();
    stdio_bypass(const stdio_bypass&) = delete;
    stdio_bypass& operator=(const stdio_bypass&) = delete;
};

// text_writer-compatible function that writes to stdout inside a bypass scope, so a text sink
// can print to the console without feeding its output back into Clio. ctx is unused.
status stdio_bypass_write(void* ctx, const char* text, std::size_t len) noexcept;

} // namespace clio::compat
