// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// C++ configuration of the POSIX syslog bridge (API in clio/compat/posix_syslog.h).
//
// Mapping: severity (LOG_PRI) -> clio level by RFC 5424 section 6.2.1 (LOG_EMERG emergency ..
// LOG_DEBUG debug); records are kind text, module "syslog", content "ident[pid]: message" (the
// "[pid]" part only with LOG_PID and an injected pid provider). The mask (setlogmask, LOG_MASK /
// LOG_UPTO semantics) is applied before formatting. Facility selects nothing in Clio and is not
// carried in the record (a downstream syslog sink uses its own configured facility).
//
// Thread safety: syslog()/vsyslog() are reentrant (stack buffers, atomic mask and settings).
// openlog()/closelog() update the ident pointer and options atomically but are not ordered with
// concurrent syslog() calls; as with POSIX, the ident string must stay valid until closelog().
// Not ISR-safe: formatting uses vsnprintf, which on newlib may allocate (floating point) and
// takes locks. Messages longer than CLIO_COMPAT_SYSLOG_LINE bytes are truncated.

#pragma once

#include "clio/compat/posix_syslog.h"
#include "clio/core/types.hpp"

#include <cstdint>

#ifndef CLIO_COMPAT_SYSLOG_LINE
#define CLIO_COMPAT_SYSLOG_LINE 256
#endif

namespace clio::log
{
class logger;
}

namespace clio::compat
{

struct posix_syslog_config
{
    log::logger* logger = nullptr; // nullptr: log::installed()
    // Process id for LOG_PID. Without it LOG_PID adds nothing.
    std::uint32_t (*pid)(void* ctx) noexcept = nullptr;
    void* pid_ctx = nullptr;
    // Destination for LOG_PERROR copies (a raw console). Without it LOG_PERROR adds nothing.
    void (*perror_write)(void* ctx, const char* text, std::size_t len) noexcept = nullptr;
    void* perror_ctx = nullptr;
};

struct posix_syslog_stats
{
    std::uint32_t emitted = 0;
    std::uint32_t masked = 0;  // suppressed by setlogmask
    std::uint32_t dropped = 0; // no logger, or the logger rejected the record
};

void posix_syslog_configure(const posix_syslog_config& cfg) noexcept;
[[nodiscard]] posix_syslog_stats posix_syslog_statistics() noexcept;
void posix_syslog_reset() noexcept; // test support: defaults, mask all, statistics cleared

} // namespace clio::compat
