// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 13: Persistent NOR-flash diagnostic journal with simulated interrupted-write /
// power-loss recovery and CLIOCAP1 capture export.

#include "clio/core/wire.hpp"
#include "clio/journal/journal.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{

class sim_nor_flash final : public clio::journal::storage
{
public:
    static constexpr std::uint32_t k_block_size = 512U;
    static constexpr std::uint32_t k_block_count = 4U;
    static constexpr std::uint32_t k_total_size = k_block_size * k_block_count;

    sim_nor_flash() noexcept
    {
        std::memset(m_mem, 0xFF, sizeof m_mem);
    }

    void arm_power_cut_after(std::size_t bytes) noexcept
    {
        m_power_cut_armed = true;
        m_bytes_until_cut = bytes;
    }

    void restore_power() noexcept
    {
        m_power_cut_armed = false;
        m_bytes_until_cut = 0U;
    }

    [[nodiscard]] clio::journal::geometry geom() const noexcept override
    {
        clio::journal::geometry g{};
        g.total_size = k_total_size;
        g.read_size = 1U;
        g.program_size = 4U;
        g.erase_size = k_block_size;
        g.erased_value = 0xFFU;
        g.erase_required = true;
        g.emergency_safe = true;
        return g;
    }

    clio::status read(std::uint32_t addr, void* dst, std::size_t n) noexcept override
    {
        if (addr > k_total_size || n > (k_total_size - addr))
        {
            return clio::status::invalid_argument;
        }
        std::memcpy(dst, m_mem + addr, n);
        return clio::status::ok;
    }

    clio::status program(std::uint32_t addr, const void* src, std::size_t n) noexcept override
    {
        if (addr > k_total_size || n > (k_total_size - addr) || (addr % 4U) != 0U || (n % 4U) != 0U)
        {
            return clio::status::invalid_argument;
        }
        const auto* bytes = static_cast<const std::uint8_t*>(src);
        for (std::size_t i = 0; i < n; ++i)
        {
            if (m_power_cut_armed)
            {
                if (m_bytes_until_cut == 0U)
                {
                    return clio::status::io_error; // simulated abrupt power loss
                }
                --m_bytes_until_cut;
            }
            // NOR flash semantics: programming can only clear bits (1 -> 0).
            m_mem[addr + i] &= bytes[i];
        }
        return clio::status::ok;
    }

    clio::status erase(std::uint32_t block_addr) noexcept override
    {
        if ((block_addr % k_block_size) != 0U || block_addr >= k_total_size)
        {
            return clio::status::invalid_argument;
        }
        std::memset(m_mem + block_addr, 0xFF, k_block_size);
        return clio::status::ok;
    }

private:
    std::uint8_t m_mem[k_total_size]{};
    bool m_power_cut_armed = false;
    std::size_t m_bytes_until_cut = 0U;
};

std::uint8_t g_scratch[128];
std::uint8_t g_payload_buf[512];
std::uint8_t g_frame_buf[600];

struct visit_ctx
{
    std::uint32_t count = 0;
};

bool on_journal_record(void* ctx, const clio::journal::record_info&, clio::bytes_view) noexcept
{
    ++static_cast<visit_ctx*>(ctx)->count;
    return true;
}

struct export_ctx
{
    std::size_t total_bytes = 0;
    bool magic_ok = false;
};

clio::status capture_byte_sink(void* ctx, clio::bytes_view chunk) noexcept
{
    auto* e = static_cast<export_ctx*>(ctx);
    if (e->total_bytes == 0U && chunk.size >= 8U && std::memcmp(chunk.data, "CLIOCAP1", 8U) == 0)
    {
        e->magic_ok = true;
    }
    e->total_bytes += chunk.size;
    return clio::status::ok;
}

} // namespace

int main()
{
    sim_nor_flash flash;

    clio::journal::config cfg{};
    cfg.journal_id = 0x44415131U; // "DAQ1"
    cfg.scratch = {g_scratch, sizeof g_scratch};

    // --- Boot 1: Format partition, commit 3 records, then simulate power loss mid-write ---
    clio::journal::journal j_boot1(flash);
    if (!clio::ok(j_boot1.format(cfg)))
    {
        std::fprintf(stderr, "journal::format failed\n");
        return 1;
    }

    const char* records[3] = {
        "boot1: system started",
        "boot1: calibration loaded",
        "boot1: thermal warning 78C",
    };
    for (const char* rec : records)
    {
        const clio::bytes_view bv{reinterpret_cast<const std::uint8_t*>(rec), std::strlen(rec)};
        if (!clio::ok(j_boot1.append(bv)))
        {
            return 1;
        }
    }
    if (!clio::ok(j_boot1.sync()))
    {
        return 1;
    }

    // Cut power after 20 bytes into the 4th record (header partially/fully written, no commit).
    flash.arm_power_cut_after(20U);
    const char torn[] = "boot1: interrupted write during brownout";
    const clio::status torn_st =
        j_boot1.append({reinterpret_cast<const std::uint8_t*>(torn), sizeof(torn) - 1U});
    if (clio::ok(torn_st))
    {
        std::fprintf(stderr, "expected power-cut write to fail\n");
        return 1;
    }

    // --- Boot 2: Power restored; mount() recovers committed records and seals the torn block ---
    flash.restore_power();
    clio::journal::journal j_boot2(flash);
    if (!clio::ok(j_boot2.mount(cfg)))
    {
        std::fprintf(stderr, "journal::mount after power loss failed\n");
        return 1;
    }

    visit_ctx v_after_mount{};
    clio::journal::enumerate_summary sum_after_mount{};
    if (!clio::ok(j_boot2.for_each({g_payload_buf, sizeof g_payload_buf}, &on_journal_record,
                                   &v_after_mount, &sum_after_mount)))
    {
        return 1;
    }

    // Append a new post-recovery record on the next clean erase block.
    const char post[] = "boot2: recovered cleanly after brownout";
    if (!clio::ok(j_boot2.append({reinterpret_cast<const std::uint8_t*>(post), sizeof(post) - 1U})))
    {
        return 1;
    }
    if (!clio::ok(j_boot2.sync()))
    {
        return 1;
    }

    export_ctx exp{};
    if (!clio::ok(j_boot2.export_capture({g_payload_buf, sizeof g_payload_buf},
                                         {g_frame_buf, sizeof g_frame_buf}, &capture_byte_sink,
                                         &exp)))
    {
        return 1;
    }

    const clio::journal::stats st2 = j_boot2.get_stats();
    std::printf("Summary: recovered=%u incomplete=%zu sealed_blocks=%u post_write_seq=%u "
                "export_bytes=%zu magic_ok=%d\n",
                v_after_mount.count, sum_after_mount.incomplete, st2.sealed_blocks,
                st2.last_written_sequence, exp.total_bytes, exp.magic_ok ? 1 : 0);

    return (v_after_mount.count == 3U && st2.sealed_blocks >= 1U && exp.magic_ok &&
            exp.total_bytes > 8U)
               ? 0
               : 1;
}
