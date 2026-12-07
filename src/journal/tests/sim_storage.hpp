// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Host test helper: RAM-backed storage simulator with fault injection.
//
// NOR mode models erase granularity, program granularity, 1->0-only programming (programming a
// bit from 0 to 1 is a violation), at most one program per program unit between erases, and
// per-block wear counts. Block-device mode models an SD-like card: no erase, sectors overwritten,
// and an optional volatile write cache that is flushed by sync() (optionally in reverse order)
// or evicted when it exceeds a limit.
//
// Faults: power cut after N more media bytes (the byte at the cut is partially programmed),
// power cut during the Nth erase with K bytes erased (from the start or the end), bit flips.
// After a cut every operation fails with io_error until power_cycle().

#pragma once

#include "clio/journal/journal.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace jtest
{

using clio::status;
using clio::journal::geometry;

class sim_storage final : public clio::journal::storage
{
public:
    struct options
    {
        geometry g{};
        bool nor = true;          // 1->0 programming and single program per unit
        bool write_cache = false; // block device with volatile cache
        bool reverse_flush = false;
        std::size_t cache_limit = 0; // evict oldest when more entries than this (0 = never)
    };

    explicit sim_storage(const options& o)
        : m_opt(o)
        , mem(o.g.total_size, o.g.erased_value)
        , m_unit_programmed(o.g.total_size / o.g.program_size, 0)
        , wear(o.g.total_size / o.g.erase_size, 0)
    {
    }

    [[nodiscard]] geometry geom() const noexcept override
    {
        return m_opt.g;
    }

    status read(std::uint32_t addr, void* dst, std::size_t n) noexcept override
    {
        if (!powered)
        {
            return status::io_error;
        }
        if (!aligned(addr, n, m_opt.g.read_size))
        {
            ++violations;
            return status::invalid_argument;
        }
        ++reads;
        std::memcpy(dst, mem.data() + addr, n);
        for (const auto& w : m_cache)
        {
            overlay(w, addr, static_cast<std::uint8_t*>(dst), n);
        }
        return status::ok;
    }

    status program(std::uint32_t addr, const void* src, std::size_t n) noexcept override
    {
        if (!powered)
        {
            return status::io_error;
        }
        if (!aligned(addr, n, m_opt.g.program_size))
        {
            ++violations;
            return status::invalid_argument;
        }
        if (on_program != nullptr)
        {
            on_program(hook_ctx);
        }
        const auto* s = static_cast<const std::uint8_t*>(src);
        if (m_opt.write_cache)
        {
            // A cache holds the latest content of a sector: a rewrite replaces the queued one.
            std::erase_if(m_cache,
                          [&](const write& w) { return w.addr == addr && w.bytes.size() == n; });
            m_cache.push_back(write{addr, std::vector<std::uint8_t>(s, s + n)});
            while (m_opt.cache_limit != 0 && m_cache.size() > m_opt.cache_limit)
            {
                const write w = m_cache.front();
                m_cache.erase(m_cache.begin());
                if (media_program(w.addr, w.bytes.data(), w.bytes.size()) != status::ok)
                {
                    return status::io_error;
                }
            }
            return status::ok;
        }
        return media_program(addr, s, n);
    }

    status erase(std::uint32_t addr) noexcept override
    {
        if (!powered)
        {
            return status::io_error;
        }
        const std::uint32_t b = m_opt.g.erase_size;
        if (!m_opt.g.erase_required || addr % b != 0 || addr + b > mem.size())
        {
            ++violations;
            return status::invalid_argument;
        }
        if (erase_budget == 0)
        {
            const std::uint32_t k = erase_cut_bytes < b ? erase_cut_bytes : b;
            for (std::uint32_t i = 0; i < k; ++i)
            {
                const std::uint32_t at = erase_from_end ? addr + b - 1U - i : addr + i;
                mem[at] = m_opt.g.erased_value;
            }
            powered = false;
            return status::io_error;
        }
        if (erase_budget > 0)
        {
            --erase_budget;
        }
        std::memset(mem.data() + addr, m_opt.g.erased_value, b);
        const std::uint32_t p = m_opt.g.program_size;
        std::fill(m_unit_programmed.begin() + addr / p, m_unit_programmed.begin() + (addr + b) / p,
                  0);
        ++wear[addr / b];
        ++erase_ops;
        return status::ok;
    }

    status sync() noexcept override
    {
        if (!powered)
        {
            return status::io_error;
        }
        ++syncs;
        while (!m_cache.empty())
        {
            write w;
            if (m_opt.reverse_flush)
            {
                w = m_cache.back();
                m_cache.pop_back();
            }
            else
            {
                w = m_cache.front();
                m_cache.erase(m_cache.begin());
            }
            if (media_program(w.addr, w.bytes.data(), w.bytes.size()) != status::ok)
            {
                return status::io_error;
            }
        }
        return status::ok;
    }

    void power_cycle()
    {
        powered = true;
        m_cache.clear();
        program_budget = -1;
        erase_budget = -1;
    }

    void flip_bit(std::uint32_t addr, unsigned bit)
    {
        mem[addr] = static_cast<std::uint8_t>(mem[addr] ^ (1U << bit));
    }

    // Fault injection controls.
    std::int64_t program_budget = -1; // media bytes before power is cut (-1 = never)
    std::int64_t erase_budget = -1;   // erases that complete before the cut one (-1 = never)
    std::uint32_t erase_cut_bytes = 0;
    bool erase_from_end = false;
    bool powered = true;

    void (*on_program)(void* ctx) noexcept = nullptr;
    void* hook_ctx = nullptr;

    // Observations.
    std::uint64_t media_bytes = 0;
    std::uint64_t erase_ops = 0;
    std::uint64_t reads = 0;
    std::uint64_t syncs = 0;
    std::uint64_t violations = 0;

private:
    struct write
    {
        std::uint32_t addr = 0;
        std::vector<std::uint8_t> bytes;
    };

    [[nodiscard]] bool aligned(std::uint32_t addr, std::size_t n, std::uint32_t g) const
    {
        return addr % g == 0 && n % g == 0 && addr + n <= mem.size();
    }

    static void overlay(const write& w, std::uint32_t addr, std::uint8_t* dst, std::size_t n)
    {
        const std::uint64_t lo = addr > w.addr ? addr : w.addr;
        const std::uint64_t hi_a = std::uint64_t{addr} + n;
        const std::uint64_t hi_w = std::uint64_t{w.addr} + w.bytes.size();
        const std::uint64_t hi = hi_a < hi_w ? hi_a : hi_w;
        for (std::uint64_t i = lo; i < hi; ++i)
        {
            dst[i - addr] = w.bytes[i - w.addr];
        }
    }

    status media_program(std::uint32_t addr, const std::uint8_t* s, std::size_t n) noexcept
    {
        const std::uint32_t p = m_opt.g.program_size;
        if (m_opt.nor)
        {
            for (std::uint32_t u = addr / p; u < (addr + n) / p; ++u)
            {
                if (m_unit_programmed[u] != 0)
                {
                    ++violations; // programmed twice without erase
                }
                m_unit_programmed[u] = 1;
            }
        }
        for (std::size_t i = 0; i < n; ++i)
        {
            std::uint8_t& cell = mem[addr + i];
            if (program_budget == 0)
            {
                // Interrupted program: some bits of this byte made it.
                cell = m_opt.nor ? static_cast<std::uint8_t>(cell & (s[i] | 0xF0U))
                                 : static_cast<std::uint8_t>((cell & 0xF0U) | (s[i] & 0x0FU));
                powered = false;
                return status::io_error;
            }
            if (program_budget > 0)
            {
                --program_budget;
            }
            if (m_opt.nor)
            {
                if ((cell & s[i]) != s[i])
                {
                    ++violations; // would need a 0 -> 1 transition
                }
                cell = static_cast<std::uint8_t>(cell & s[i]);
            }
            else
            {
                cell = s[i];
            }
            ++media_bytes;
        }
        return status::ok;
    }

    options m_opt;

public:
    std::vector<std::uint8_t> mem;

private:
    std::vector<std::uint8_t> m_unit_programmed;
    std::vector<write> m_cache;

public:
    std::vector<std::uint32_t> wear;
};

} // namespace jtest
