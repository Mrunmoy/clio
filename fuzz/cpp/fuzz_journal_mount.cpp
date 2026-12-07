// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Journal recovery: mount() and enumeration over arbitrary partition contents (torn writes,
// bit flips, foreign data). Mount must never write, so program/erase trap.

#include "clio/journal/journal.hpp"

#include <cstring>

namespace
{
constexpr std::uint32_t k_block = 256;
constexpr std::uint32_t k_blocks = 8;

class fuzz_storage final : public clio::journal::storage
{
public:
    std::uint8_t mem[k_block * k_blocks];
    [[nodiscard]] clio::journal::geometry geom() const noexcept override
    {
        clio::journal::geometry g{};
        g.total_size = sizeof(mem);
        g.read_size = 1;
        g.program_size = 4;
        g.erase_size = k_block;
        return g;
    }
    clio::status read(std::uint32_t a, void* d, std::size_t n) noexcept override
    {
        if (a > sizeof(mem) || n > sizeof(mem) - a)
        {
            __builtin_trap(); // journal read outside its partition
        }
        std::memcpy(d, mem + a, n);
        return clio::status::ok;
    }
    clio::status program(std::uint32_t a, const void* s, std::size_t n) noexcept override
    {
        if (!writable || a > sizeof(mem) || n > sizeof(mem) - a)
        {
            __builtin_trap(); // mount must never write; writes stay inside the partition
        }
        // NOR flash semantics: programming can only clear bits.
        const auto* src = static_cast<const std::uint8_t*>(s);
        for (std::size_t i = 0; i < n; ++i)
        {
            mem[a + i] &= src[i];
        }
        return clio::status::ok;
    }
    clio::status erase(std::uint32_t a) noexcept override
    {
        if (!writable || a % k_block != 0 || a >= sizeof(mem))
        {
            __builtin_trap();
        }
        std::memset(mem + a, 0xFF, k_block);
        return clio::status::ok;
    }
    bool writable = false;
};

bool visit(void* ctx, const clio::journal::record_info& info, clio::bytes_view p) noexcept
{
    auto* max = static_cast<std::uint32_t*>(ctx);
    if (p.size != info.length || info.length > *max)
    {
        __builtin_trap();
    }
    return true;
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    static fuzz_storage st;
    static std::uint8_t scratch[128];
    static std::uint8_t payload[k_block];
    std::memset(st.mem, 0xFF, sizeof(st.mem));
    if (size > 2 && data[0] == 0xA5)
    {
        // Structured mode: format and append records taken from the input, then corrupt the
        // medium with (offset, value) edits from the rest, like a power cut or bit rot.
        st.writable = true;
        clio::journal::journal w(st);
        clio::journal::config wc{};
        wc.scratch = {scratch, sizeof(scratch)};
        if (w.format(wc) == clio::status::ok)
        {
            std::size_t i = 2;
            while (i < size && data[i] != 0)
            {
                const std::size_t n = data[i++] % 64U + 1U;
                const std::size_t take = n < size - i ? n : size - i;
                (void)w.append({data + i, take});
                i += take;
            }
            for (++i; i + 2 < size; i += 3)
            {
                st.mem[((static_cast<std::size_t>(data[i]) << 8U) | data[i + 1]) % sizeof(st.mem)] =
                    data[i + 2];
            }
        }
        st.writable = false;
    }
    else
    {
        std::memcpy(st.mem, data, size < sizeof(st.mem) ? size : sizeof(st.mem));
    }
    clio::journal::journal j(st);
    clio::journal::config cfg{};
    cfg.erased_is_empty = size > 0 && (data[0] & 1U);
    cfg.max_records = size > 1 ? data[1] % 8U : 0U;
    cfg.scratch = {scratch, sizeof(scratch)};
    if (j.mount(cfg) != clio::status::ok)
    {
        return 0;
    }
    std::uint32_t max = j.max_payload();
    if (max > sizeof(payload))
    {
        __builtin_trap();
    }
    clio::journal::enumerate_summary sum{};
    (void)j.for_each({payload, sizeof(payload)}, &visit, &max, &sum);
    return 0;
}
