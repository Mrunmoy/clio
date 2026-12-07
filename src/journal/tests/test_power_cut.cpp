// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Systematic power-cut campaigns. For every cut point of a scripted workload: cut power, remount,
// and check against an independent model of what was acknowledged and made durable:
//   - every returned record is byte-identical to a payload that was submitted (never torn);
//   - records come back in submission order with strictly increasing sequence numbers;
//   - the newest G durable records are all present, where G is a retention bound derived from
//     the geometry alone;
//   - the journal can append after recovery and the new records survive another remount;
//   - the simulated flash saw no 0->1 program, double program or misaligned access.

#include "journal_test_util.hpp"

#include <gtest/gtest.h>

#include <iostream>
#include <set>

using namespace jtest;
using clio::status;

namespace
{

struct model
{
    std::set<std::uint32_t> attempted;
    std::vector<std::uint32_t> acked;
    std::size_t durable = 0; // acked[0, durable) are durable
};

struct workload
{
    std::uint32_t records = 0;
    std::uint32_t max_len = 0;
    std::uint32_t sync_every = 3;
    bool cached = false;
};

// Returns false once the device has lost power.
bool run(jr::journal& j, model& m, const workload& w, std::uint32_t first_id)
{
    for (std::uint32_t id = first_id; id < first_id + w.records; ++id)
    {
        m.attempted.insert(id);
        const auto p = payload(id, w.max_len);
        if (j.append(bytes_view{p.data(), p.size()}) != status::ok)
        {
            return false;
        }
        m.acked.push_back(id);
        if (!w.cached)
        {
            m.durable = m.acked.size();
        }
        if ((id + 1U) % w.sync_every == 0)
        {
            if (j.sync() != status::ok)
            {
                return false;
            }
            m.durable = m.acked.size();
        }
    }
    if (j.sync() != status::ok)
    {
        return false;
    }
    m.durable = m.acked.size();
    return true;
}

struct verify_result
{
    std::size_t records = 0;
    std::size_t incomplete = 0;
    std::size_t sealed = 0;
};

// Mounts and verifies against the model.
verify_result verify(sim_storage& sim, const jr::config& cfg, const model& m, const workload& w,
                     std::size_t guarantee, const char* what, std::int64_t point)
{
    jr::journal j(sim);
    const status st = j.mount(cfg);
    EXPECT_EQ(st, status::ok) << what << " " << point;
    if (st != status::ok)
    {
        return {};
    }
    std::vector<entry> got;
    std::vector<std::uint8_t> buf(j.max_payload());
    jr::enumerate_summary sum{};
    EXPECT_EQ(j.for_each(clio::mutable_bytes{buf.data(), buf.size()}, collect, &got, &sum),
              status::ok);
    std::set<std::uint32_t> present;
    for (std::size_t i = 0; i < got.size(); ++i)
    {
        const std::uint32_t id = id_of(got[i]);
        EXPECT_TRUE(m.attempted.count(id) == 1) << what << " " << point << " unknown id " << id;
        EXPECT_EQ(got[i].bytes, payload(id, w.max_len)) << what << " " << point << " torn " << id;
        if (i > 0)
        {
            EXPECT_GT(id, id_of(got[i - 1])) << what << " " << point;
            EXPECT_GT(got[i].info.sequence, got[i - 1].info.sequence) << what << " " << point;
        }
        present.insert(id);
    }
    const std::size_t from = m.durable > guarantee ? m.durable - guarantee : 0;
    for (std::size_t i = from; i < m.durable; ++i)
    {
        EXPECT_TRUE(present.count(m.acked[i]) == 1)
            << what << " " << point << " lost durable id " << m.acked[i];
    }
    return verify_result{got.size(), sum.incomplete, j.get_stats().sealed_blocks};
}

struct campaign_stats
{
    std::size_t cut_points = 0;
    std::size_t recovered = 0;
    std::size_t with_incomplete = 0; // cut points whose recovery saw a torn record
    std::size_t with_seal = 0;       // cut points whose mount abandoned the rest of a block
};

// One cut: format (no faults), arm the fault, run, power-cycle, verify, continue, verify again.
template <class Arm>
void one_cut(const sim_storage::options& o, std::size_t scratch, const workload& w, std::size_t g1,
             std::size_t g2, Arm&& arm, const char* what, std::int64_t point, campaign_stats& cs)
{
    harness h(o, scratch);
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    model m;
    arm(h.sim);
    const bool completed = run(h.j, m, w, 0);
    (void)completed;
    h.sim.power_cycle();
    const verify_result v = verify(h.sim, h.cfg, m, w, g1, what, point);
    cs.recovered += v.records;
    cs.with_incomplete += v.incomplete != 0 ? 1U : 0U;
    cs.with_seal += v.sealed != 0 ? 1U : 0U;
    // Acknowledged but not durable records may or may not have survived; later syncs do not
    // make them durable.
    m.acked.resize(m.durable);

    jr::journal j2(h.sim);
    ASSERT_EQ(j2.mount(h.cfg), status::ok);
    workload more = w;
    more.records = 4;
    ASSERT_TRUE(run(j2, m, more, 100000));
    (void)verify(h.sim, h.cfg, m, w, g2, what, point);
    EXPECT_EQ(h.sim.violations, 0U) << what << " " << point;
    ++cs.cut_points;
}

struct baseline
{
    std::uint64_t program_bytes = 0;
    std::uint64_t erases = 0;
};

baseline measure(const sim_storage::options& o, std::size_t scratch, const workload& w)
{
    harness h(o, scratch);
    EXPECT_EQ(h.j.format(h.cfg), status::ok);
    const std::uint64_t b0 = h.sim.media_bytes;
    const std::uint64_t e0 = h.sim.erase_ops;
    model m;
    EXPECT_TRUE(run(h.j, m, w, 0));
    EXPECT_EQ(h.sim.violations, 0U);
    return baseline{h.sim.media_bytes - b0, h.sim.erase_ops - e0};
}

} // namespace

TEST(journal_power_cut, nor_flash_every_program_byte)
{
    const auto o = nor_options(6);
    workload w{};
    w.records = 64;
    w.max_len = 60;
    // Largest footprint: align8(24 + 59) + 8 = 96; block payload area 512 - 32 = 480.
    const std::size_t q = (512U - 32U) / 96U;
    const std::size_t g1 = (6U - 2U) * q - 1U;
    const std::size_t g2 = (6U - 3U) * q - 1U;
    const baseline b = measure(o, 64, w);
    ASSERT_GT(b.erases, 6U) << "workload must wrap";
    campaign_stats cs;
    for (std::int64_t cut = 0; cut <= static_cast<std::int64_t>(b.program_bytes); ++cut)
    {
        one_cut(
            o, 64, w, g1, g2, [cut](sim_storage& s) { s.program_budget = cut; }, "program-cut", cut,
            cs);
        if (HasFatalFailure() || HasNonfatalFailure())
        {
            break;
        }
    }
    std::cout << "[ campaign ] NOR program cuts: " << cs.cut_points << " cut points over "
              << b.program_bytes << " programmed bytes, " << cs.recovered
              << " records recovered in total, " << cs.with_incomplete
              << " with a torn record detected, " << cs.with_seal << " with a sealed block\n";
    EXPECT_EQ(cs.cut_points, b.program_bytes + 1U);
}

TEST(journal_power_cut, nor_flash_every_erase)
{
    const auto o = nor_options(6);
    workload w{};
    w.records = 64;
    w.max_len = 60;
    const std::size_t q = (512U - 32U) / 96U;
    const std::size_t g1 = (6U - 2U) * q - 1U;
    const std::size_t g2 = (6U - 3U) * q - 1U;
    const baseline b = measure(o, 64, w);
    campaign_stats cs;
    for (std::int64_t e = 0; e < static_cast<std::int64_t>(b.erases); ++e)
    {
        for (std::uint32_t k : {0U, 1U, 31U, 256U, 511U})
        {
            for (bool from_end : {false, true})
            {
                one_cut(
                    o, 64, w, g1, g2,
                    [=](sim_storage& s)
                    {
                        s.erase_budget = e;
                        s.erase_cut_bytes = k;
                        s.erase_from_end = from_end;
                    },
                    "erase-cut", e * 1000 + k, cs);
            }
        }
    }
    std::cout << "[ campaign ] NOR erase cuts: " << cs.cut_points << " cut points over " << b.erases
              << " erases, " << cs.with_seal << " with a sealed block\n";
    EXPECT_EQ(cs.cut_points, b.erases * 10U);
}

TEST(journal_power_cut, nor_flash_large_program_unit)
{
    // 32-byte program unit (e.g. STM32H7 flash word), 2 KiB blocks, 64-byte scratch.
    sim_storage::options o{};
    o.g = clio::journal::geometry{4U * 2048U, 1, 32, 2048, 0xFF, true, false};
    o.nor = true;
    workload w{};
    w.records = 50;
    w.max_len = 200;
    const std::size_t fp = (24U + 199U + 31U) / 32U * 32U + 32U;
    const std::size_t q = (2048U - 32U) / fp;
    const std::size_t g1 = (4U - 2U) * q - 1U;
    const std::size_t g2 = (4U - 3U) * q - 1U;
    const baseline b = measure(o, 64, w);
    campaign_stats cs;
    for (std::int64_t cut = 0; cut <= static_cast<std::int64_t>(b.program_bytes); cut += 3)
    {
        one_cut(
            o, 64, w, g1, g2, [cut](sim_storage& s) { s.program_budget = cut; }, "program-cut-32",
            cut, cs);
    }
    std::cout << "[ campaign ] NOR (32-byte unit) program cuts: " << cs.cut_points
              << " cut points (every 3rd byte of " << b.program_bytes << "), " << cs.with_incomplete
              << " with a torn record detected\n";
}

namespace
{

void block_device_campaign(bool reverse, std::size_t cache_limit, const char* name)
{
    auto o = sd_options(6);
    o.write_cache = true;
    o.reverse_flush = reverse;
    o.cache_limit = cache_limit;
    workload w{};
    w.records = 30;
    w.max_len = 700;
    w.cached = true;
    // Largest footprint: align512(24 + 699) + 512 = 1536; payload area 4096 - 512.
    const std::size_t q = (4096U - 512U) / 1536U;
    const std::size_t g1 = (6U - 2U) * q - 1U;
    const std::size_t g2 = (6U - 3U) * q - 1U;
    const baseline b = measure(o, 512, w);
    campaign_stats cs;
    for (std::int64_t cut = 0; cut <= static_cast<std::int64_t>(b.program_bytes); cut += 64)
    {
        one_cut(
            o, 512, w, g1, g2, [cut](sim_storage& s) { s.program_budget = cut; }, name, cut, cs);
        if (::testing::Test::HasFailure())
        {
            break;
        }
    }
    // Cuts with nothing flushed beyond the last sync (cache lost at an arbitrary append).
    std::cout << "[ campaign ] block device (" << name << "): " << cs.cut_points
              << " cut points, every 64 bytes of " << b.program_bytes << " media bytes, "
              << cs.with_incomplete << " with a torn record detected, " << cs.with_seal
              << " with a sealed block\n";
}

} // namespace

TEST(journal_power_cut, block_device_write_cache_in_order)
{
    block_device_campaign(false, 0, "sd-in-order");
}

TEST(journal_power_cut, block_device_write_cache_reversed_with_eviction)
{
    block_device_campaign(true, 4, "sd-reversed-evict4");
}

TEST(journal_power_cut, block_device_cache_lost_at_every_append)
{
    // Power lost after each append without a sync: whatever was only in the cache disappears.
    auto o = sd_options(6);
    o.write_cache = true;
    o.cache_limit = 3;
    workload w{};
    w.records = 30;
    w.max_len = 700;
    w.cached = true;
    w.sync_every = 4;
    std::size_t points = 0;
    for (std::uint32_t stop = 0; stop < w.records; ++stop)
    {
        harness h(o, 512);
        ASSERT_EQ(h.j.format(h.cfg), status::ok);
        model m;
        // Run `stop` records but drop the final sync by cutting power right after.
        for (std::uint32_t id = 0; id < stop; ++id)
        {
            m.attempted.insert(id);
            const auto p = payload(id, w.max_len);
            ASSERT_EQ(h.j.append(bytes_view{p.data(), p.size()}), status::ok);
            m.acked.push_back(id);
            if ((id + 1U) % w.sync_every == 0)
            {
                ASSERT_EQ(h.j.sync(), status::ok);
                m.durable = m.acked.size();
            }
        }
        h.sim.power_cycle();
        (void)verify(h.sim, h.cfg, m, w, 7, "cache-loss", stop);
        ++points;
    }
    std::cout << "[ campaign ] block device cache-loss points: " << points << "\n";
}

TEST(journal_power_cut, random_bit_flips_never_return_wrong_bytes)
{
    // Flip one random bit anywhere in a populated journal, 2000 times with a fixed seed. A flip
    // may lose records but must never produce a record that differs from what was written.
    std::uint32_t seed = 12345U;
    const auto next = [&seed]
    {
        seed = seed * 1664525U + 1013904223U;
        return seed;
    };
    workload w{};
    w.records = 40;
    w.max_len = 60;
    std::size_t lost_total = 0;
    for (int trial = 0; trial < 2000; ++trial)
    {
        harness h(nor_options(6));
        ASSERT_EQ(h.j.format(h.cfg), status::ok);
        model m;
        ASSERT_TRUE(run(h.j, m, w, 0));
        const std::uint32_t addr = next() % static_cast<std::uint32_t>(h.sim.mem.size());
        h.sim.flip_bit(addr, next() % 8U);
        const std::size_t got = verify(h.sim, h.cfg, m, w, 0, "bitflip", trial).records;
        lost_total += m.acked.size() - got;
    }
    std::cout << "[ campaign ] bit flips: 2000 trials, " << lost_total
              << " records not returned in total (never a wrong record)\n";
}
