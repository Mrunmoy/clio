// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/core/wire.hpp"

#include <cstring>

namespace clio::wire
{

void writer::raw(const void* src, std::size_t n) noexcept
{
    if (n > remaining())
    {
        m_overflow = true;
        n = remaining();
    }
    if (n != 0)
    {
        std::memcpy(m_dst + m_pos, src, n);
        m_pos += n;
    }
}

bool reader::u8(std::uint8_t& v) noexcept
{
    if (m_pos >= m_n)
    {
        return false;
    }
    v = m_src[m_pos++];
    return true;
}

bool reader::u16(std::uint16_t& v) noexcept
{
    if (remaining() < 2)
    {
        return false;
    }
    v = static_cast<std::uint16_t>(m_src[m_pos] | (m_src[m_pos + 1] << 8U));
    m_pos += 2;
    return true;
}

bool reader::u32(std::uint32_t& v) noexcept
{
    if (remaining() < 4)
    {
        return false;
    }
    v = 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        v |= static_cast<std::uint32_t>(m_src[m_pos + i]) << (8U * i);
    }
    m_pos += 4;
    return true;
}

bool reader::u64(std::uint64_t& v) noexcept
{
    if (remaining() < 8)
    {
        return false;
    }
    v = 0;
    for (unsigned i = 0; i < 8; ++i)
    {
        v |= static_cast<std::uint64_t>(m_src[m_pos + i]) << (8U * i);
    }
    m_pos += 8;
    return true;
}

bool reader::uleb(std::uint64_t& v) noexcept
{
    v = 0;
    for (unsigned i = 0; i < 10; ++i)
    {
        std::uint8_t b = 0;
        if (!u8(b))
        {
            return false;
        }
        if (i == 9 && (b & 0x7EU) != 0)
        {
            return false; // more than 64 significant bits
        }
        v |= static_cast<std::uint64_t>(b & 0x7FU) << (7U * i);
        if ((b & 0x80U) == 0)
        {
            return true;
        }
    }
    return false;
}

bool reader::zigzag(std::int64_t& v) noexcept
{
    std::uint64_t u = 0;
    if (!uleb(u))
    {
        return false;
    }
    v = static_cast<std::int64_t>((u >> 1U) ^ (~(u & 1U) + 1U));
    return true;
}

bool reader::take(std::size_t n, bytes_view& out) noexcept
{
    if (n > remaining())
    {
        return false;
    }
    out = {m_src + m_pos, n};
    m_pos += n;
    return true;
}

void write_header(writer& w, const header& h) noexcept
{
    w.u8(static_cast<std::uint8_t>(h.k));
    w.u8(h.flags);
    w.u8(h.lvl);
    w.u8(h.argc);
    w.u16(h.module);
    w.u16(h.body_len);
    w.u32(h.event_id);
    w.u32(h.sequence);
}

void write_optional(writer& w, const header& h, const optional_fields& o) noexcept
{
    if ((h.flags & f_timestamp) != 0)
    {
        w.u64(o.timestamp);
        w.u8(o.clock_domain);
    }
    if ((h.flags & f_context) != 0)
    {
        w.u32(o.context);
    }
    if ((h.flags & f_core) != 0)
    {
        w.u8(o.core);
    }
}

status parse_record(bytes_view in, parsed_record& out) noexcept
{
    reader r(in.data, in.size);
    std::uint8_t k = 0;
    if (!r.u8(k) || !r.u8(out.h.flags) || !r.u8(out.h.lvl) || !r.u8(out.h.argc) ||
        !r.u16(out.h.module) || !r.u16(out.h.body_len) || !r.u32(out.h.event_id) ||
        !r.u32(out.h.sequence))
    {
        return status::corrupt;
    }
    if (k < static_cast<std::uint8_t>(kind::log) || k > static_cast<std::uint8_t>(kind::profile))
    {
        return status::corrupt;
    }
    if (out.h.lvl > CLIO_LEVEL_EMERGENCY)
    {
        return status::corrupt;
    }
    out.h.k = static_cast<kind>(k);
    if (out.h.body_len > r.remaining())
    {
        return status::corrupt;
    }
    reader body(in.data + k_header_size, out.h.body_len);
    out.opt = {};
    if ((out.h.flags & f_timestamp) != 0)
    {
        if (!body.u64(out.opt.timestamp) || !body.u8(out.opt.clock_domain))
        {
            return status::corrupt;
        }
    }
    if ((out.h.flags & f_context) != 0 && !body.u32(out.opt.context))
    {
        return status::corrupt;
    }
    if ((out.h.flags & f_core) != 0 && !body.u8(out.opt.core))
    {
        return status::corrupt;
    }
    out.args = {in.data + k_header_size + body.position(), body.remaining()};
    out.record_size = k_header_size + out.h.body_len;
    return status::ok;
}

status read_arg(reader& r, arg_value& out) noexcept
{
    std::uint8_t t = 0;
    if (!r.u8(t))
    {
        return status::corrupt;
    }
    out = {};
    out.t = static_cast<tag>(t);
    switch (out.t)
    {
        case tag::boolean:
        {
            std::uint8_t v = 0;
            if (!r.u8(v) || v > 1U)
            {
                return status::corrupt;
            }
            out.u = v;
            return status::ok;
        }
        case tag::character:
        {
            std::uint8_t v = 0;
            if (!r.u8(v))
            {
                return status::corrupt;
            }
            out.u = v;
            return status::ok;
        }
        case tag::uint:
        case tag::pointer: return r.uleb(out.u) ? status::ok : status::corrupt;
        case tag::sint:
        case tag::enumeration: return r.zigzag(out.s) ? status::ok : status::corrupt;
        case tag::f32:
        {
            std::uint32_t bits = 0;
            if (!r.u32(bits))
            {
                return status::corrupt;
            }
            float f = 0;
            std::memcpy(&f, &bits, sizeof f);
            out.f = static_cast<double>(f);
            return status::ok;
        }
        case tag::f64:
        {
            std::uint64_t bits = 0;
            if (!r.u64(bits))
            {
                return status::corrupt;
            }
            std::memcpy(&out.f, &bits, sizeof out.f);
            return status::ok;
        }
        case tag::str:
        case tag::bytes:
        {
            std::uint64_t n = 0;
            if (!r.uleb(n) || n > r.remaining())
            {
                return status::corrupt;
            }
            return r.take(static_cast<std::size_t>(n), out.b) ? status::ok : status::corrupt;
        }
    }
    return status::corrupt;
}

namespace
{
constexpr std::uint32_t make_crc_entry(std::uint32_t c) noexcept
{
    for (int k = 0; k < 8; ++k)
    {
        c = (c & 1U) != 0 ? 0xEDB88320U ^ (c >> 1U) : c >> 1U;
    }
    return c;
}

struct crc_table
{
    std::uint32_t v[16];
};

constexpr crc_table make_table() noexcept
{
    // 4-bit table: 64 bytes of flash, adequate speed for diagnostic volumes.
    crc_table t{};
    for (std::uint32_t i = 0; i < 16; ++i)
    {
        std::uint32_t c = i;
        for (int k = 0; k < 4; ++k)
        {
            c = (c & 1U) != 0 ? 0xEDB88320U ^ (c >> 1U) : c >> 1U;
        }
        t.v[i] = c;
    }
    return t;
}
constexpr crc_table k_crc = make_table();
static_assert(make_crc_entry(1) == 0x77073096U);
} // namespace

std::uint32_t crc32(const void* data, std::size_t n, std::uint32_t crc) noexcept
{
    const auto* p = static_cast<const std::uint8_t*>(data);
    crc = ~crc;
    for (std::size_t i = 0; i < n; ++i)
    {
        crc ^= p[i];
        crc = k_crc.v[crc & 0xFU] ^ (crc >> 4U);
        crc = k_crc.v[crc & 0xFU] ^ (crc >> 4U);
    }
    return ~crc;
}

std::size_t cobs_encode(const std::uint8_t* src, std::size_t n, std::uint8_t* dst,
                        std::size_t cap) noexcept
{
    if (cap < cobs_max_encoded(n))
    {
        return 0;
    }
    std::size_t out = 1;
    std::size_t code_pos = 0;
    std::uint8_t code = 1;
    for (std::size_t i = 0; i < n; ++i)
    {
        if (src[i] == 0)
        {
            dst[code_pos] = code;
            code_pos = out++;
            code = 1;
        }
        else
        {
            dst[out++] = src[i];
            ++code;
            if (code == 0xFF)
            {
                dst[code_pos] = code;
                code_pos = out++;
                code = 1;
            }
        }
    }
    dst[code_pos] = code;
    return out;
}

namespace
{
std::size_t cobs_decode_status(const std::uint8_t* src, std::size_t n, std::uint8_t* dst,
                               std::size_t cap, status& st) noexcept
{
    std::size_t in = 0;
    std::size_t out = 0;
    while (in < n)
    {
        const std::uint8_t code = src[in++];
        if (code == 0)
        {
            st = status::corrupt;
            return 0;
        }
        for (std::uint8_t i = 1; i < code; ++i)
        {
            if (in >= n || src[in] == 0)
            {
                st = status::corrupt;
                return 0;
            }
            if (out >= cap)
            {
                st = status::no_space;
                return 0;
            }
            dst[out++] = src[in++];
        }
        if (code != 0xFF && in < n)
        {
            if (out >= cap)
            {
                st = status::no_space;
                return 0;
            }
            dst[out++] = 0;
        }
    }
    st = status::ok;
    return out;
}
} // namespace

std::size_t cobs_decode(const std::uint8_t* src, std::size_t n, std::uint8_t* dst,
                        std::size_t cap) noexcept
{
    status st = status::ok;
    return cobs_decode_status(src, n, dst, cap, st);
}

std::size_t frame_record(bytes_view record, std::uint8_t* dst, std::size_t cap) noexcept
{
    // Encode record and CRC in one pass through a small staging copy of the CRC bytes.
    if (record.size > CLIO_MAX_EVENT_SIZE * 64U)
    {
        return 0;
    }
    const std::size_t total = record.size + 4;
    const std::size_t need = cobs_max_encoded(total) + 1;
    if (cap < need)
    {
        return 0;
    }
    const std::uint32_t crc = crc32(record.data, record.size);
    // Incremental COBS over two segments.
    std::size_t out = 1;
    std::size_t code_pos = 0;
    std::uint8_t code = 1;
    auto push = [&](std::uint8_t b)
    {
        if (b == 0)
        {
            dst[code_pos] = code;
            code_pos = out++;
            code = 1;
        }
        else
        {
            dst[out++] = b;
            ++code;
            if (code == 0xFF)
            {
                dst[code_pos] = code;
                code_pos = out++;
                code = 1;
            }
        }
    };
    for (std::size_t i = 0; i < record.size; ++i)
    {
        push(record.data[i]);
    }
    for (unsigned i = 0; i < 4; ++i)
    {
        push(static_cast<std::uint8_t>(crc >> (8U * i)));
    }
    dst[code_pos] = code;
    dst[out++] = 0;
    return out;
}

std::size_t unframe_record(bytes_view frame, std::uint8_t* dst, std::size_t cap,
                           status& st) noexcept
{
    if ((frame.data == nullptr && frame.size != 0) || (dst == nullptr && cap != 0))
    {
        st = status::invalid_argument;
        return 0;
    }
    const std::size_t n = cobs_decode_status(frame.data, frame.size, dst, cap, st);
    if (st != status::ok)
    {
        return 0;
    }
    if (n < k_header_size + 4)
    {
        st = status::corrupt;
        return 0;
    }
    const std::size_t len = n - 4;
    std::uint32_t stored = 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        stored |= static_cast<std::uint32_t>(dst[len + i]) << (8U * i);
    }
    if (crc32(dst, len) != stored)
    {
        st = status::corrupt;
        return 0;
    }
    st = status::ok;
    return len;
}

} // namespace clio::wire
