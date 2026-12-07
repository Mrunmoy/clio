// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Shared helpers for flight-recorder tests.

#pragma once

#include "clio/flight_recorder/recorder.hpp"

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace fr_test
{

namespace fr = clio::flight_recorder;

// 8-byte aligned byte buffer standing in for retained RAM.
class region_buffer
{
public:
    explicit region_buffer(std::size_t bytes)
        : m_words((bytes + 7U) / 8U, 0)
        , m_size(bytes)
    {
    }
    [[nodiscard]] std::uint8_t* data()
    {
        return reinterpret_cast<std::uint8_t*>(m_words.data());
    }
    [[nodiscard]] const std::uint8_t* data() const
    {
        return reinterpret_cast<const std::uint8_t*>(m_words.data());
    }
    [[nodiscard]] std::size_t size() const
    {
        return m_size;
    }
    [[nodiscard]] clio::mutable_bytes bytes()
    {
        return clio::mutable_bytes{data(), m_size};
    }
    [[nodiscard]] clio::bytes_view view() const
    {
        return clio::bytes_view{data(), m_size};
    }
    // Simulated reset that preserves RAM: the same bytes appear in a fresh buffer.
    [[nodiscard]] region_buffer copy() const
    {
        region_buffer r(m_size);
        std::memcpy(r.data(), data(), m_size);
        return r;
    }

private:
    std::vector<std::uint64_t> m_words;
    std::size_t m_size;
};

struct decoded
{
    std::uint32_t sequence;
    std::vector<std::uint8_t> payload;
    bool operator==(const decoded&) const = default;
};

struct decode_result
{
    clio::status st = clio::status::ok;
    fr::region_info info{};
    fr::scan_summary summary{};
    std::vector<decoded> records;
};

inline decode_result decode(clio::bytes_view region)
{
    decode_result r;
    r.st = fr::parse_region(region, r.info);
    if (r.st != clio::status::ok)
    {
        return r;
    }
    std::vector<fr::record_ref> refs(r.info.capacity / 16U + 1U);
    r.st = fr::scan_records(region, r.info, refs.data(), refs.size(), r.summary);
    if (r.st != clio::status::ok)
    {
        return r;
    }
    for (std::size_t i = 0; i < r.summary.records; ++i)
    {
        const clio::bytes_view p = fr::record_payload(region, refs[i]);
        r.records.push_back(
            decoded{refs[i].sequence, std::vector<std::uint8_t>(p.data, p.data + p.size)});
    }
    return r;
}

// Bitwise zlib-compatible CRC-32 with chaining, written independently of clio::wire::crc32.
inline std::uint32_t ref_crc32(const std::uint8_t* p, std::size_t n, std::uint32_t crc = 0)
{
    crc = ~crc;
    for (std::size_t i = 0; i < n; ++i)
    {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b)
        {
            crc = (crc & 1U) != 0 ? (crc >> 1U) ^ 0xEDB88320U : crc >> 1U;
        }
    }
    return ~crc;
}

inline std::uint32_t rd32(const std::uint8_t* p)
{
    return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8U) | (std::uint32_t{p[2]} << 16U) |
           (std::uint32_t{p[3]} << 24U);
}

} // namespace fr_test
