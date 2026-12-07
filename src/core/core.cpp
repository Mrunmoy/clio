// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/core/types.hpp"

namespace clio
{

const char* to_string(status s) noexcept
{
    switch (s)
    {
        case status::ok: return "ok";
        case status::no_space: return "no_space";
        case status::truncated: return "truncated";
        case status::invalid_argument: return "invalid_argument";
        case status::not_found: return "not_found";
        case status::corrupt: return "corrupt";
        case status::io_error: return "io_error";
        case status::unsupported: return "unsupported";
        case status::busy: return "busy";
        case status::would_block: return "would_block";
        case status::not_formatted: return "not_formatted";
        case status::disabled: return "disabled";
        case status::detached: return "detached";
    }
    return "unknown";
}

const char* to_string(level l) noexcept
{
    switch (l)
    {
        case level::trace: return "TRACE";
        case level::debug: return "DEBUG";
        case level::info: return "INFO";
        case level::notice: return "NOTICE";
        case level::warning: return "WARNING";
        case level::error: return "ERROR";
        case level::critical: return "CRITICAL";
        case level::alert: return "ALERT";
        case level::emergency: return "EMERGENCY";
        case level::off: return "OFF";
    }
    return "?";
}

} // namespace clio
