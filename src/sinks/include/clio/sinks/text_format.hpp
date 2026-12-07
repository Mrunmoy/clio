// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Device-side text rendering of records into a bounded caller-owned buffer.
//
// Format strings use "{}" placeholders filled with the record's tagged arguments in order
// ("{{" and "}}" are literal braces; "{:x}" renders an integer in hexadecimal; any other text
// between braces is treated as "{}"). Arguments without a placeholder are appended as
// " [a, b]"; placeholders without an argument render as "{?}". Output never exceeds the buffer;
// a cut sets truncated(). Floating-point values are rendered with at most 6 fractional digits
// and are approximate (not round-trip). No allocation, no locale, no stdio; safe in any
// context that may run the code (bounded loops).

#pragma once

#include "clio/core/types.hpp"
#include "clio/core/wire.hpp"
#include "clio/sinks/dictionary.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace clio::sinks
{

class text_buffer
{
public:
    constexpr text_buffer(char* dst, std::size_t cap) noexcept
        : m_dst(dst)
        , m_cap(dst != nullptr ? cap : 0)
        , m_orig_cap(dst != nullptr ? cap : 0)
    {
    }

    void put(char c) noexcept
    {
        if (m_len < m_cap)
        {
            m_dst[m_len++] = c;
        }
        else
        {
            m_truncated = true;
        }
    }
    void put(std::string_view s) noexcept
    {
        for (char c : s)
        {
            put(c);
        }
    }
    void put_u64(std::uint64_t v, unsigned base = 10, unsigned min_digits = 1) noexcept;
    void put_i64(std::int64_t v) noexcept;
    void put_f64(double v) noexcept;
    // Escapes control characters (\n, \r, \t, \xNN) so one record stays on one line.
    void put_escaped(std::string_view s) noexcept;

    // Reserves the last n bytes (e.g. for a newline that must survive truncation).
    void reserve_tail(std::size_t n) noexcept
    {
        m_cap = m_cap > n ? m_cap - n : 0;
    }
    void release_tail(std::size_t n) noexcept
    {
        const std::size_t avail = m_orig_cap - m_cap;
        m_cap += n < avail ? n : avail;
    }

    [[nodiscard]] std::string_view view() const noexcept
    {
        return {m_dst, m_len};
    }
    [[nodiscard]] std::size_t size() const noexcept
    {
        return m_len;
    }
    [[nodiscard]] bool truncated() const noexcept
    {
        return m_truncated;
    }
    void mark_truncated() noexcept
    {
        m_truncated = true;
    }

private:
    char* m_dst;
    std::size_t m_cap;
    std::size_t m_orig_cap;
    std::size_t m_len = 0;
    bool m_truncated = false;
};

// Renders one decoded argument.
void put_arg(text_buffer& out, const wire::arg_value& a, bool hex = false) noexcept;

// Expands `fmt` with the tagged arguments in `args`. Returns corrupt if the argument area is
// malformed (output then holds what was rendered before the fault).
status format_args(std::string_view fmt, bytes_view args, std::uint8_t argc,
                   text_buffer& out) noexcept;

struct format_options
{
    bool timestamp = true; // "[<ticks>@d<domain>] " when the record carries one
    bool sequence = false; // "#<sequence> "
    bool level = true;     // "INFO " for log / event / text records
    bool module = true;    // "<module>: "
    bool newline = true;   // terminating '\n' (kept even when the line is truncated)
};

// Renders a whole record as one line: prefix, then the message by kind (log: dictionary format
// string; event: name and field=value pairs; text: the text; loss: counter names and values;
// other kinds: kind name, event id and arguments). Without a dictionary entry the event id and
// the raw arguments are shown. Returns ok, truncated or corrupt.
status format_record(const wire::parsed_record& rec, const dictionary& dict,
                     const format_options& opt, text_buffer& out) noexcept;

[[nodiscard]] const char* kind_name(wire::kind k) noexcept;
[[nodiscard]] const char* loss_counter_name(std::uint64_t id) noexcept;

} // namespace clio::sinks
