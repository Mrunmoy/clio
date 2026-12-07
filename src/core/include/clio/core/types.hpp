// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Shared vocabulary types: status codes, severities, byte views.

#pragma once

#include "clio/core/config.hpp"

#include <cstddef>
#include <cstdint>

namespace clio
{

enum class status : std::uint8_t
{
    ok = 0,
    no_space,         // capacity exhausted; record not accepted
    truncated,        // accepted with a shortened argument or payload
    invalid_argument, // caller error
    not_found,        // nothing available / unknown identifier
    corrupt,          // integrity check failed
    io_error,         // injected backend reported failure
    unsupported,      // feature compiled out or not provided by the backend
    busy,             // resource temporarily owned elsewhere; retry later
    would_block,      // non-blocking operation could not complete now
    not_formatted,    // storage region holds no recognised journal and was left untouched
    disabled,         // filtered out by configuration
    detached,         // sink not attached
};

[[nodiscard]] constexpr bool ok(status s) noexcept
{
    return s == status::ok || s == status::truncated;
}

[[nodiscard]] const char* to_string(status s) noexcept;

enum class level : std::uint8_t
{
    trace = CLIO_LEVEL_TRACE,
    debug = CLIO_LEVEL_DEBUG,
    info = CLIO_LEVEL_INFO,
    notice = CLIO_LEVEL_NOTICE,
    warning = CLIO_LEVEL_WARNING,
    error = CLIO_LEVEL_ERROR,
    critical = CLIO_LEVEL_CRITICAL,
    alert = CLIO_LEVEL_ALERT,
    emergency = CLIO_LEVEL_EMERGENCY,
    off = CLIO_LEVEL_OFF,
};

[[nodiscard]] const char* to_string(level l) noexcept;

// RFC 5424 section 6.2.1 severity (0 = Emergency .. 7 = Debug). trace maps to Debug.
[[nodiscard]] constexpr std::uint8_t to_syslog_severity(level l) noexcept
{
    switch (l)
    {
        case level::emergency: return 0;
        case level::alert: return 1;
        case level::critical: return 2;
        case level::error: return 3;
        case level::warning: return 4;
        case level::notice: return 5;
        case level::info: return 6;
        default: return 7;
    }
}

[[nodiscard]] constexpr level from_syslog_severity(std::uint8_t s) noexcept
{
    constexpr level map[8] = {level::emergency, level::alert,   level::critical, level::error,
                              level::warning,   level::notice,  level::info,     level::debug};
    return s < 8 ? map[s] : level::debug;
}

// Non-owning view of bytes. std::span is avoided in the wire layer so the header stays usable in
// freestanding builds whose library lacks <span>.
struct bytes_view
{
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

struct mutable_bytes
{
    std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

// Argument wrapper for bounded byte sequences in log and event calls.
struct bytes_arg
{
    const void* data;
    std::size_t size;
};

} // namespace clio
