// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Clio record wire format, version 1. Normative description: docs/EVENT_FORMAT.md.
//
// All multi-byte integers are little-endian. Records are byte streams with no alignment
// requirement; nothing is serialised by copying a C++ object.

#pragma once

#include "clio/core/types.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::wire
{

inline constexpr std::uint8_t k_format_version = 1;
inline constexpr std::size_t k_header_size = 16;

enum class kind : std::uint8_t
{
    log = 1,     // CLIO_<LEVEL> message; args described by dictionary entry
    event = 2,   // CLIO_EVENT structured event
    text = 3,    // pre-formatted text (stdio / iostream / POSIX syslog bridges)
    trace = 4,   // span / instant / counter / scheduler event, see trace_op
    metric = 5,  // metric snapshot
    loss = 6,    // loss accounting snapshot
    session = 7, // build id, boot id, clock domains
    crash = 8,   // crash record (payload: crash format, docs/CRASH_FORMAT.md)
    profile = 9, // profiling sample
};

enum flags : std::uint8_t
{
    f_timestamp = 1U << 0U,   // u64 ticks + u8 clock domain follow the fixed header
    f_context = 1U << 1U,     // u32 context id follows
    f_core = 1U << 2U,        // u8 core id follows
    f_truncated = 1U << 3U,   // at least one argument was shortened
    f_interrupt = 1U << 4U,   // emitted from interrupt context
    f_dict_shadow = 1U << 5U, // reserved
};

// Argument type tags (one byte precedes every argument value).
enum class tag : std::uint8_t
{
    boolean = 0x01, // u8 0/1
    uint = 0x02,    // ULEB128
    sint = 0x03,    // zigzag ULEB128
    f32 = 0x04,     // IEEE-754 binary32 LE
    f64 = 0x05,     // IEEE-754 binary64 LE
    str = 0x06,     // ULEB128 length + bytes (not NUL terminated)
    bytes = 0x07,   // ULEB128 length + bytes
    enumeration = 0x08, // zigzag ULEB128 of the underlying value
    pointer = 0x09, // ULEB128 address (diagnostic only; never an identity)
    character = 0x0A, // u8
};

// Fixed 16-byte header.
struct header
{
    kind k = kind::log;
    std::uint8_t flags = 0;
    std::uint8_t lvl = 0;
    std::uint8_t argc = 0;
    std::uint16_t module = 0;
    std::uint16_t body_len = 0; // bytes after the fixed header
    std::uint32_t event_id = 0;
    std::uint32_t sequence = 0;
};

struct optional_fields
{
    std::uint64_t timestamp = 0;
    std::uint8_t clock_domain = 0;
    std::uint32_t context = 0;
    std::uint8_t core = 0;
};

// Bounded little-endian writer. Never writes past the destination; overflow is sticky.
class writer
{
public:
    constexpr writer(std::uint8_t* dst, std::size_t cap) noexcept
        : m_dst(dst)
        , m_cap(cap)
    {
    }

    constexpr void u8(std::uint8_t v) noexcept
    {
        if (m_pos < m_cap)
        {
            m_dst[m_pos] = v;
            ++m_pos;
        }
        else
        {
            m_overflow = true;
        }
    }
    constexpr void u16(std::uint16_t v) noexcept
    {
        u8(static_cast<std::uint8_t>(v));
        u8(static_cast<std::uint8_t>(v >> 8U));
    }
    constexpr void u32(std::uint32_t v) noexcept
    {
        for (unsigned i = 0; i < 4; ++i)
        {
            u8(static_cast<std::uint8_t>(v >> (8U * i)));
        }
    }
    constexpr void u64(std::uint64_t v) noexcept
    {
        for (unsigned i = 0; i < 8; ++i)
        {
            u8(static_cast<std::uint8_t>(v >> (8U * i)));
        }
    }
    constexpr void uleb(std::uint64_t v) noexcept
    {
        do
        {
            auto b = static_cast<std::uint8_t>(v & 0x7FU);
            v >>= 7U;
            if (v != 0)
            {
                b |= 0x80U;
            }
            u8(b);
        } while (v != 0);
    }
    constexpr void sleb_zigzag(std::int64_t v) noexcept
    {
        uleb((static_cast<std::uint64_t>(v) << 1U) ^ static_cast<std::uint64_t>(v >> 63));
    }
    void raw(const void* src, std::size_t n) noexcept;

    [[nodiscard]] constexpr std::size_t size() const noexcept
    {
        return m_pos;
    }
    [[nodiscard]] constexpr std::size_t remaining() const noexcept
    {
        return m_cap - m_pos;
    }
    [[nodiscard]] constexpr bool overflow() const noexcept
    {
        return m_overflow;
    }
    // Patches a previously written u16 (used for body_len).
    constexpr void patch_u16(std::size_t at, std::uint16_t v) noexcept
    {
        if (m_cap >= 2 && at <= m_cap - 2)
        {
            m_dst[at] = static_cast<std::uint8_t>(v);
            m_dst[at + 1] = static_cast<std::uint8_t>(v >> 8U);
        }
    }

private:
    std::uint8_t* m_dst;
    std::size_t m_cap;
    std::size_t m_pos = 0;
    bool m_overflow = false;
};

// Bounded reader for untrusted input. Every accessor reports failure instead of reading past end.
class reader
{
public:
    constexpr reader(const std::uint8_t* src, std::size_t n) noexcept
        : m_src(src)
        , m_n(n)
    {
    }

    [[nodiscard]] bool u8(std::uint8_t& v) noexcept;
    [[nodiscard]] bool u16(std::uint16_t& v) noexcept;
    [[nodiscard]] bool u32(std::uint32_t& v) noexcept;
    [[nodiscard]] bool u64(std::uint64_t& v) noexcept;
    [[nodiscard]] bool uleb(std::uint64_t& v) noexcept; // rejects > 10 bytes and > 64 bits
    [[nodiscard]] bool zigzag(std::int64_t& v) noexcept;
    [[nodiscard]] bool take(std::size_t n, bytes_view& out) noexcept;

    [[nodiscard]] std::size_t position() const noexcept
    {
        return m_pos;
    }
    [[nodiscard]] std::size_t remaining() const noexcept
    {
        return m_n - m_pos;
    }

private:
    const std::uint8_t* m_src;
    std::size_t m_n;
    std::size_t m_pos = 0;
};

void write_header(writer& w, const header& h) noexcept;
void write_optional(writer& w, const header& h, const optional_fields& o) noexcept;

// Parses and validates the fixed header and optional fields. On success `body` covers the
// argument area (after optional fields) and `record_size` is the complete record length.
struct parsed_record
{
    header h;
    optional_fields opt;
    bytes_view args;
    std::size_t record_size = 0;
};
[[nodiscard]] status parse_record(bytes_view in, parsed_record& out) noexcept;

// Decoded argument value (views point into the source record).
struct arg_value
{
    tag t = tag::uint;
    std::uint64_t u = 0;
    std::int64_t s = 0;
    double f = 0.0;
    bytes_view b{};
};
[[nodiscard]] status read_arg(reader& r, arg_value& out) noexcept;

// IEEE 802.3 CRC-32 (reflected, poly 0xEDB88320, init/xorout 0xFFFFFFFF), as zlib.crc32.
[[nodiscard]] std::uint32_t crc32(const void* data, std::size_t n,
                                  std::uint32_t crc = 0) noexcept;

// Consistent Overhead Byte Stuffing. encode() output never contains 0x00; the caller appends the
// 0x00 frame delimiter. Return 0 when the destination is too small.
[[nodiscard]] constexpr std::size_t cobs_max_encoded(std::size_t n) noexcept
{
    return n + (n / 254U) + 1U;
}
[[nodiscard]] std::size_t cobs_encode(const std::uint8_t* src, std::size_t n, std::uint8_t* dst,
                                      std::size_t cap) noexcept;
// Decodes one frame without its delimiter. Returns 0 on malformed input or overflow.
[[nodiscard]] std::size_t cobs_decode(const std::uint8_t* src, std::size_t n, std::uint8_t* dst,
                                      std::size_t cap) noexcept;

// Frame = COBS(record || crc32_le(record)) || 0x00.
[[nodiscard]] std::size_t frame_record(bytes_view record, std::uint8_t* dst,
                                       std::size_t cap) noexcept;
// Decodes and verifies one frame body (delimiter excluded) into dst. Returns record length or 0.
[[nodiscard]] std::size_t unframe_record(bytes_view frame, std::uint8_t* dst, std::size_t cap,
                                         status& st) noexcept;

} // namespace clio::wire
