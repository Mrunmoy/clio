// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// RFC 5424 message formatting and transport framing. Normative description: docs/SYSLOG.md.
//
// Section references are to RFC 5424 (The Syslog Protocol), RFC 3339 (timestamps), RFC 6587
// (TCP framing), RFC 5425 (TLS transport) and RFC 5426 (UDP transport). RFC 5848 (signed syslog)
// is not implemented.
//
// Everything here is pure computation over caller-owned buffers: no allocation, no clock reads,
// bounded loops. Safe from any context that may run it, including ISRs (but see the sink).

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace clio::syslog
{

// RFC 5424 section 6.2.1, Table 1.
enum class facility : std::uint8_t
{
    kern = 0,
    user = 1,
    mail = 2,
    daemon = 3,
    auth = 4,
    syslog = 5,
    lpr = 6,
    news = 7,
    uucp = 8,
    cron = 9,
    authpriv = 10,
    ftp = 11,
    ntp = 12,
    audit = 13,
    alert = 14,
    clock = 15,
    local0 = 16,
    local1 = 17,
    local2 = 18,
    local3 = 19,
    local4 = 20,
    local5 = 21,
    local6 = 22,
    local7 = 23,
};

// Field limits from the RFC 5424 section 6 ABNF.
inline constexpr std::size_t k_max_hostname = 255;
inline constexpr std::size_t k_max_app_name = 48;
inline constexpr std::size_t k_max_procid = 128;
inline constexpr std::size_t k_max_msgid = 32;
inline constexpr std::size_t k_max_sd_name = 32;
inline constexpr std::uint8_t k_version = 1;
// RFC 5426 section 3.2 / RFC 5424 section 6.1: every receiver accepts 480 octets; receivers
// SHOULD accept 2048. RFC 5425 section 4.3.1: TLS receivers MUST accept 2048, SHOULD 8192.
inline constexpr std::size_t k_min_receiver_size = 480;
inline constexpr std::size_t k_recommended_size = 2048;

[[nodiscard]] constexpr std::uint8_t pri(facility f, std::uint8_t severity) noexcept
{
    return static_cast<std::uint8_t>(static_cast<std::uint8_t>(f) * 8U + severity);
}

[[nodiscard]] constexpr bool is_printusascii(char c) noexcept
{
    return c >= 33 && c <= 126;
}

// SD-NAME: 1*32 PRINTUSASCII except '=', SP, ']', '"' (section 6.3.2 / 6.3.3).
[[nodiscard]] bool valid_sd_name(std::string_view s) noexcept;
// SD-ID: SD-NAME that is either IANA registered (timeQuality, origin, meta; section 7) or of
// the form name@<private enterprise number> (section 6.3.2).
[[nodiscard]] bool valid_sd_id(std::string_view s) noexcept;
// HOSTNAME / APP-NAME / PROCID / MSGID content: 1..max PRINTUSASCII (empty means NILVALUE).
[[nodiscard]] bool valid_header_field(std::string_view s, std::size_t max) noexcept;
// RFC 3629 UTF-8, shortest form only, no surrogates, at most U+10FFFF.
[[nodiscard]] bool valid_utf8(std::string_view s) noexcept;

// Copies `in` into dst replacing every non-PRINTUSASCII octet by '_' and cutting at max.
// Returns the sanitised view (empty input stays empty = NILVALUE).
[[nodiscard]] std::string_view sanitize_header_field(std::string_view in, char* dst,
                                                     std::size_t max) noexcept;

// A point in time for TIMESTAMP (section 6.2.3). Leap seconds cannot be represented.
struct timestamp
{
    bool present = false;          // false: NILVALUE
    std::int64_t unix_seconds = 0; // seconds since 1970-01-01T00:00:00Z
    std::uint32_t microseconds = 0;
    std::uint8_t frac_digits = 6;    // 0..6 digits of TIME-SECFRAC
    std::int16_t offset_minutes = 0; // local offset; 0 renders "Z"
};

// Builds a timestamp from a record time stamp. Only a realtime_unix clock domain gives
// wall-clock time; ticks are scaled by domain.frequency_hz (0 means nanoseconds, the
// clock_kind::realtime_unix convention). Any other domain yields NILVALUE.
[[nodiscard]] timestamp timestamp_from_ticks(std::uint64_t ticks, const clock_domain& d) noexcept;

// Renders an RFC 3339 / RFC 5424 section 6.2.3 timestamp ("-" if not present or the year is
// outside 0000..9999). Returns the length written (0 if cap is too small; max 32 bytes).
std::size_t format_timestamp(const timestamp& ts, char* dst, std::size_t cap) noexcept;

struct sd_param
{
    std::string_view name;
    std::string_view value; // unescaped UTF-8; the formatter escapes '"', '\' and ']'
};

struct sd_element
{
    std::string_view id;
    const sd_param* params = nullptr;
    std::size_t count = 0;
};

struct message
{
    facility fac = facility::user;
    std::uint8_t severity = 6;
    timestamp ts{};
    std::string_view hostname; // empty: NILVALUE
    std::string_view app_name;
    std::string_view procid;
    std::string_view msgid;
    const sd_element* sd = nullptr;
    std::size_t sd_count = 0;
    std::string_view msg;  // empty: no MSG part
    bool msg_utf8 = false; // prefix MSG with the UTF-8 BOM (section 6.4); msg must be UTF-8
};

// Formats a SYSLOG-MSG (section 6) into dst. Header fields, SD names and SD-IDs are validated,
// not repaired: invalid_argument if any violates the ABNF (use sanitize_header_field first).
// If the message does not fit, MSG is cut at the end (section 6.1) on a UTF-8 character
// boundary when msg_utf8 is set and truncated is returned; no_space if even the header and
// STRUCTURED-DATA do not fit.
status format(const message& m, char* dst, std::size_t cap, std::size_t& len) noexcept;

// RFC 6587 section 3.4.1 / RFC 5425 section 4.3: SYSLOG-FRAME = MSG-LEN SP SYSLOG-MSG.
// Writes the frame for `msg` into dst. no_space if it does not fit.
status frame_octet_counted(std::string_view msg, char* dst, std::size_t cap,
                           std::size_t& len) noexcept;

// Number of decimal digits plus the separating space that frame_octet_counted adds.
[[nodiscard]] std::size_t octet_count_overhead(std::size_t msg_len) noexcept;

} // namespace clio::syslog
