// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#pragma once

#include "sim_storage.hpp"

#include <vector>

namespace jtest
{

namespace jr = clio::journal;
using clio::bytes_view;

// NOR flash: 6 x 512-byte erase blocks, 8-byte program unit, byte reads.
inline sim_storage::options nor_options(std::uint32_t blocks = 6)
{
    sim_storage::options o{};
    o.g.total_size = blocks * 512U;
    o.g.read_size = 1;
    o.g.program_size = 8;
    o.g.erase_size = 512;
    o.g.erased_value = 0xFF;
    o.g.erase_required = true;
    o.nor = true;
    return o;
}

// SD-like block device: 512-byte sectors, no erase, journal blocks of 8 sectors.
inline sim_storage::options sd_options(std::uint32_t blocks = 6)
{
    sim_storage::options o{};
    o.g.total_size = blocks * 4096U;
    o.g.read_size = 512;
    o.g.program_size = 512;
    o.g.erase_size = 4096;
    o.g.erased_value = 0x00;
    o.g.erase_required = false;
    o.nor = false;
    return o;
}

// Self-identifying payload: id (u32 LE) followed by bytes derived from the id.
inline std::vector<std::uint8_t> payload(std::uint32_t id, std::uint32_t max_len)
{
    const std::uint32_t len = 4U + (id * 37U + 11U) % (max_len - 4U);
    std::vector<std::uint8_t> v(len);
    for (unsigned i = 0; i < 4; ++i)
    {
        v[i] = static_cast<std::uint8_t>(id >> (8U * i));
    }
    for (std::uint32_t i = 4; i < len; ++i)
    {
        v[i] = static_cast<std::uint8_t>(id * 13U + i * 101U);
    }
    return v;
}

struct entry
{
    jr::record_info info;
    std::vector<std::uint8_t> bytes;
};

inline bool collect(void* ctx, const jr::record_info& info, bytes_view p) noexcept
{
    static_cast<std::vector<entry>*>(ctx)->push_back(
        entry{info, std::vector<std::uint8_t>(p.data, p.data + p.size)});
    return true;
}

struct harness
{
    explicit harness(const sim_storage::options& o, std::size_t scratch_size = 64)
        : sim(o)
        , scratch(scratch_size)
        , j(sim)
    {
        cfg.scratch = clio::mutable_bytes{scratch.data(), scratch.size()};
    }
    std::vector<entry> records(jr::enumerate_summary* sum = nullptr)
    {
        std::vector<entry> out;
        std::vector<std::uint8_t> buf(j.max_payload());
        (void)j.for_each(clio::mutable_bytes{buf.data(), buf.size()}, collect, &out, sum);
        return out;
    }

    sim_storage sim;
    std::vector<std::uint8_t> scratch;
    jr::config cfg{};
    jr::journal j;
};

inline std::uint32_t id_of(const entry& e)
{
    return std::uint32_t{e.bytes[0]} | (std::uint32_t{e.bytes[1]} << 8U) |
           (std::uint32_t{e.bytes[2]} << 16U) | (std::uint32_t{e.bytes[3]} << 24U);
}

} // namespace jtest
