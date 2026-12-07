// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Strict RFC 5424 parser used for validation and tests. It accepts exactly the section 6 ABNF
// plus the textual MUST rules (PRI without leading zeros, VERSION 1, RFC 3339 dates that
// exist, no leap seconds, SD-ID registered or name@PEN, each SD-ID at most once, '"', '\' and
// ']' escaped inside PARAM-VALUE, PARAM-VALUE and BOM-prefixed MSG valid shortest-form UTF-8).
// Anything else is rejected with status::corrupt; a well-formed message of another VERSION
// yields status::unsupported. Views in the result point into the input.
//
// Pure computation, no allocation, bounded by the input length.

#pragma once

#include "clio/core/types.hpp"
#include "clio/syslog/rfc5424.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace clio::syslog
{

struct parsed_timestamp
{
    bool present = false;
    unsigned year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    std::uint32_t microseconds = 0; // TIME-SECFRAC scaled to microseconds
    std::uint8_t frac_digits = 0;
    std::int16_t offset_minutes = 0;
    std::int64_t unix_seconds = 0; // UTC instant
};

struct parsed_message
{
    std::uint8_t prival = 0;
    std::uint8_t facility = 0;
    std::uint8_t severity = 0;
    std::uint16_t version = 0;
    parsed_timestamp ts{};
    std::string_view timestamp; // raw text ("-" for NILVALUE)
    std::string_view hostname;  // empty for NILVALUE
    std::string_view app_name;
    std::string_view procid;
    std::string_view msgid;
    std::string_view structured_data; // raw, escapes kept; empty for NILVALUE
    std::size_t sd_elements = 0;
    bool has_msg = false;
    bool msg_bom = false;
    std::string_view msg; // without the BOM
};

[[nodiscard]] status parse(std::string_view in, parsed_message& out) noexcept;

// Validates and parses a TIMESTAMP field (RFC 5424 section 6.2.3, RFC 3339 section 5.6).
[[nodiscard]] status parse_timestamp(std::string_view in, parsed_timestamp& out) noexcept;

// Walks a validated STRUCTURED-DATA string; fn(id, name, raw_value) is called for every
// SD-PARAM and fn(id, {}, {}) for elements without parameters. raw_value keeps its escapes.
template <class F>
status for_each_sd_param(std::string_view sd, F&& fn) noexcept
{
    std::size_t i = 0;
    while (i < sd.size())
    {
        if (sd[i] != '[')
        {
            return status::corrupt;
        }
        ++i;
        std::size_t s = i;
        while (i < sd.size() && sd[i] != ' ' && sd[i] != ']')
        {
            ++i;
        }
        const std::string_view id = sd.substr(s, i - s);
        bool any = false;
        while (i < sd.size() && sd[i] == ' ')
        {
            ++i;
            s = i;
            while (i < sd.size() && sd[i] != '=')
            {
                ++i;
            }
            const std::string_view name = sd.substr(s, i - s);
            i += 2; // '="'
            s = i;
            while (i < sd.size() && sd[i] != '"')
            {
                i += sd[i] == '\\' ? 2 : 1;
            }
            if (i >= sd.size())
            {
                return status::corrupt;
            }
            fn(id, name, sd.substr(s, i - s));
            any = true;
            ++i;
        }
        if (i >= sd.size() || sd[i] != ']')
        {
            return status::corrupt;
        }
        if (!any)
        {
            fn(id, std::string_view{}, std::string_view{});
        }
        ++i;
    }
    return status::ok;
}

// Removes the section 6.3.3 escapes (\" \\ \]); other backslashes stay literal.
[[nodiscard]] status unescape_param_value(std::string_view raw, char* dst, std::size_t cap,
                                          std::size_t& len) noexcept;

// RFC 6587 section 3.4.1 / RFC 5425 section 4.3 octet-counted frame at the start of `stream`.
// ok: `msg` is the SYSLOG-MSG and `consumed` the frame length; would_block: more bytes needed;
// corrupt: not an octet-counted frame (or MSG-LEN above max_len).
[[nodiscard]] status parse_octet_counted(std::string_view stream, std::string_view& msg,
                                         std::size_t& consumed,
                                         std::size_t max_len = 1U << 20U) noexcept;

} // namespace clio::syslog
