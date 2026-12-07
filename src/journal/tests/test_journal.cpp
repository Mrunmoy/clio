// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/core/wire.hpp"
#include "journal_test_util.hpp"

#include <gtest/gtest.h>

using namespace jtest;
using clio::status;

namespace
{

bytes_view bv(const std::vector<std::uint8_t>& v)
{
    return bytes_view{v.data(), v.size()};
}

std::uint32_t rd32(const std::uint8_t* p)
{
    return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8U) | (std::uint32_t{p[2]} << 16U) |
           (std::uint32_t{p[3]} << 24U);
}

} // namespace

TEST(journal, rejects_bad_geometry_and_config)
{
    auto o = nor_options();
    o.g.erase_size = 500; // total not a multiple
    harness h(o);
    EXPECT_EQ(h.j.format(h.cfg), status::invalid_argument);
    harness h2(nor_options());
    h2.cfg.journal_id = 0;
    EXPECT_EQ(h2.j.mount(h2.cfg), status::invalid_argument);
    h2.cfg.journal_id = 1;
    h2.cfg.scratch.size = 4;
    EXPECT_EQ(h2.j.mount(h2.cfg), status::invalid_argument);
    harness h3(nor_options(1));
    EXPECT_EQ(h3.j.format(h3.cfg), status::invalid_argument); // needs two blocks
    harness h4(sd_options(), 256);
    EXPECT_EQ(h4.j.format(h4.cfg), status::invalid_argument); // scratch < program size
    EXPECT_EQ(h4.j.append(bytes_view{h4.scratch.data(), 1}), status::detached);
}

TEST(journal, layout_is_documented_little_endian)
{
    harness h(nor_options());
    h.cfg.journal_id = 0xA1B2C3D4U;
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    const std::uint8_t p[5] = {1, 2, 3, 4, 5};
    ASSERT_EQ(h.j.append(bytes_view{p, 5}), status::ok);
    const std::uint8_t* b = h.sim.mem.data();
    EXPECT_EQ(std::memcmp(b, "CLJB", 4), 0);
    EXPECT_EQ(b[4], 1);
    EXPECT_EQ(b[6], 32);
    EXPECT_EQ(rd32(b + 8), 0xA1B2C3D4U);
    EXPECT_EQ(rd32(b + 12), 1U); // block sequence
    EXPECT_EQ(rd32(b + 16), 0U); // first record sequence
    EXPECT_EQ(rd32(b + 20), 512U);
    EXPECT_EQ(rd32(b + 24), 8U);
    EXPECT_EQ(rd32(b + 28), clio::wire::crc32(b, 28));
    const std::uint8_t* r = b + 32; // block header padded to the 8-byte program unit
    EXPECT_EQ(std::memcmp(r, "CLJR", 4), 0);
    EXPECT_EQ(rd32(r + 4), 5U);
    EXPECT_EQ(rd32(r + 8), 0U);
    EXPECT_EQ(rd32(r + 12), 1U);
    EXPECT_EQ(rd32(r + 16), clio::wire::crc32(p, 5, 0xA1B2C3D4U));
    EXPECT_EQ(rd32(r + 20), clio::wire::crc32(r, 20, 0xA1B2C3D4U));
    EXPECT_EQ(std::memcmp(r + 24, p, 5), 0);
    const std::uint8_t* m = r + 32; // 24 + 5 = 29 -> 32
    EXPECT_EQ(std::memcmp(m, "CLJC", 4), 0);
    EXPECT_EQ(rd32(m + 4), ~rd32(r + 20));
    EXPECT_EQ(m[8], 0xFF); // next record slot still erased
}

TEST(journal, append_enumerate_remount_and_wrap)
{
    harness h(nor_options());
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    const std::uint32_t maxp = 60;
    for (std::uint32_t id = 0; id < 200; ++id)
    {
        ASSERT_EQ(h.j.append(bv(payload(id, maxp))), status::ok) << id;
    }
    ASSERT_EQ(h.j.sync(), status::ok);
    const auto s = h.j.get_stats();
    EXPECT_EQ(s.accepted, 200U);
    EXPECT_EQ(s.written, 200U);
    EXPECT_TRUE(s.has_durable);
    EXPECT_EQ(s.durable_sequence, 199U);
    EXPECT_EQ(h.sim.violations, 0U);

    jr::enumerate_summary sum{};
    const auto recs = h.records(&sum);
    ASSERT_FALSE(recs.empty());
    EXPECT_EQ(sum.gaps, 0U);
    EXPECT_EQ(sum.incomplete, 0U);
    EXPECT_EQ(id_of(recs.back()), 199U);
    for (std::size_t i = 0; i < recs.size(); ++i)
    {
        EXPECT_EQ(recs[i].bytes, payload(id_of(recs[i]), maxp));
        EXPECT_EQ(recs[i].info.sequence, id_of(recs[i]));
        if (i > 0)
        {
            EXPECT_EQ(id_of(recs[i]), id_of(recs[i - 1]) + 1U);
        }
    }
    // At least 4 full blocks + the current one are retained (6 blocks, one being reused).
    EXPECT_GT(recs.size(), 4U * (480U / 96U));

    // Remount from the medium and continue.
    jr::journal j2(h.sim);
    ASSERT_EQ(j2.mount(h.cfg), status::ok);
    ASSERT_EQ(j2.append(bv(payload(200, maxp))), status::ok);
    std::vector<entry> after;
    std::vector<std::uint8_t> buf(j2.max_payload());
    ASSERT_EQ(j2.for_each(clio::mutable_bytes{buf.data(), buf.size()}, collect, &after),
              status::ok);
    EXPECT_EQ(id_of(after.back()), 200U);
    EXPECT_EQ(after.back().info.sequence, 200U);
    EXPECT_EQ(h.sim.violations, 0U);
    // Wear is spread over all blocks.
    for (auto w : h.sim.wear)
    {
        EXPECT_GE(w, 3U);
    }
}

TEST(journal, mount_never_touches_unrecognised_media)
{
    harness h(nor_options());
    for (std::size_t i = 0; i < h.sim.mem.size(); ++i)
    {
        h.sim.mem[i] = static_cast<std::uint8_t>(i * 7U + 3U);
    }
    const auto before = h.sim.mem;
    EXPECT_EQ(h.j.mount(h.cfg), status::not_formatted);
    h.cfg.erased_is_empty = true;
    EXPECT_EQ(h.j.mount(h.cfg), status::not_formatted);
    EXPECT_EQ(h.sim.mem, before);
    EXPECT_EQ(h.sim.erase_ops, 0U);
    EXPECT_EQ(h.sim.media_bytes, 0U);
    EXPECT_FALSE(h.j.mounted());
}

TEST(journal, blank_media_is_not_formatted_unless_opted_in)
{
    harness h(nor_options());
    EXPECT_EQ(h.j.mount(h.cfg), status::not_formatted);
    h.cfg.erased_is_empty = true;
    ASSERT_EQ(h.j.mount(h.cfg), status::ok);
    EXPECT_TRUE(h.records().empty());
    ASSERT_EQ(h.j.append(bv(payload(1, 40))), status::ok);
    ASSERT_EQ(h.records().size(), 1U);
    EXPECT_EQ(h.sim.violations, 0U);
}

TEST(journal, foreign_journal_id_is_not_formatted)
{
    harness h(nor_options());
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    ASSERT_EQ(h.j.append(bv(payload(1, 40))), status::ok);
    const auto before = h.sim.mem;
    jr::journal other(h.sim);
    jr::config c2 = h.cfg;
    c2.journal_id = 2;
    EXPECT_EQ(other.mount(c2), status::not_formatted);
    EXPECT_EQ(h.sim.mem, before);
}

// Elysium's crash ring re-initialised itself on a corrupt header and lost its whole index. Here a
// corrupt block header loses that block only; the rest is recovered and nothing is erased.
TEST(journal, corrupt_block_header_loses_only_that_block)
{
    harness h(nor_options());
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    for (std::uint32_t id = 0; id < 30; ++id)
    {
        ASSERT_EQ(h.j.append(bv(payload(id, 60))), status::ok);
    }
    jr::enumerate_summary before{};
    const auto all = h.records(&before);
    ASSERT_GE(before.blocks, 3U);
    h.sim.flip_bit(512 + 13, 2); // block 1 header
    const auto erases = h.sim.erase_ops;
    jr::journal j2(h.sim);
    ASSERT_EQ(j2.mount(h.cfg), status::ok);
    EXPECT_EQ(h.sim.erase_ops, erases);
    std::vector<entry> after;
    std::vector<std::uint8_t> buf(j2.max_payload());
    jr::enumerate_summary sum{};
    ASSERT_EQ(j2.for_each(clio::mutable_bytes{buf.data(), buf.size()}, collect, &after, &sum),
              status::ok);
    EXPECT_LT(after.size(), all.size());
    EXPECT_GT(after.size(), 0U);
    EXPECT_EQ(sum.gaps, 1U);
    EXPECT_EQ(sum.blocks, before.blocks - 1U);
    for (const auto& e : after)
    {
        EXPECT_EQ(e.bytes, payload(id_of(e), 60));
    }
    // Newest block header corrupt: the previous block becomes newest; nothing is reinitialised.
    h.sim.flip_bit((before.blocks - 1U) * 512U + 9U, 0);
    jr::journal j3(h.sim);
    ASSERT_EQ(j3.mount(h.cfg), status::ok);
    EXPECT_EQ(h.sim.erase_ops, erases);
}

TEST(journal, bit_flips_in_record_and_marker_are_rejected)
{
    harness h(nor_options());
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    for (std::uint32_t id = 0; id < 4; ++id)
    {
        ASSERT_EQ(h.j.append(bv(payload(id, 30))), status::ok);
    }
    const auto all = h.records();
    ASSERT_EQ(all.size(), 4U);
    // Record 1 payload byte and record 2 commit marker.
    const std::uint32_t fp0 = (24U + payload(0, 30).size() + 7U) / 8U * 8U + 8U;
    const std::uint32_t r1 = 32U + fp0;
    h.sim.flip_bit(r1 + 24U + 2U, 5);
    const std::uint32_t fp1 = (24U + payload(1, 30).size() + 7U) / 8U * 8U + 8U;
    const std::uint32_t r2 = r1 + fp1;
    const std::uint32_t fp2 = (24U + payload(2, 30).size() + 7U) / 8U * 8U + 8U;
    h.sim.flip_bit(r2 + fp2 - 8U + 1U, 1);
    jr::enumerate_summary sum{};
    const auto got = h.records(&sum);
    EXPECT_EQ(sum.incomplete, 2U);
    ASSERT_EQ(got.size(), 2U);
    EXPECT_EQ(id_of(got[0]), 0U);
    EXPECT_EQ(id_of(got[1]), 3U);
    EXPECT_EQ(sum.gaps, 1U);
    // A flipped header ends the block scan (length can no longer be trusted).
    h.sim.flip_bit(r1 + 5U, 0);
    const auto got2 = h.records(&sum);
    ASSERT_EQ(got2.size(), 1U);
}

TEST(journal, retention_max_records_and_max_blocks)
{
    harness h(nor_options());
    h.cfg.max_records = 7;
    h.cfg.max_blocks = 3;
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    for (std::uint32_t id = 0; id < 50; ++id)
    {
        ASSERT_EQ(h.j.append(bv(payload(id, 60))), status::ok);
    }
    jr::enumerate_summary sum{};
    const auto got = h.records(&sum);
    ASSERT_EQ(got.size(), 7U);
    EXPECT_EQ(id_of(got.back()), 49U);
    EXPECT_EQ(id_of(got.front()), 43U);
    EXPECT_GT(sum.skipped, 0U);
    // Blocks 3..5 are never used.
    for (std::size_t i = 3 * 512; i < h.sim.mem.size(); ++i)
    {
        ASSERT_EQ(h.sim.mem[i], 0xFF);
    }
}

TEST(journal, clear_erases_and_continues_sequences)
{
    harness h(nor_options());
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    for (std::uint32_t id = 0; id < 5; ++id)
    {
        ASSERT_EQ(h.j.append(bv(payload(id, 30))), status::ok);
    }
    ASSERT_EQ(h.j.clear(), status::ok);
    EXPECT_TRUE(h.records().empty());
    ASSERT_EQ(h.j.append(bv(payload(9, 30))), status::ok);
    const auto got = h.records();
    ASSERT_EQ(got.size(), 1U);
    EXPECT_EQ(got[0].info.sequence, 5U);
    EXPECT_EQ(h.sim.violations, 0U);
}

TEST(journal, export_capture_is_a_clio_capture_file)
{
    harness h(nor_options());
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    for (std::uint32_t id = 0; id < 3; ++id)
    {
        ASSERT_EQ(
            h.j.append(bv(std::vector<std::uint8_t>(20U + id, static_cast<std::uint8_t>(id)))),
            status::ok);
    }
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> pbuf(h.j.max_payload());
    std::vector<std::uint8_t> fbuf(clio::wire::cobs_max_encoded(h.j.max_payload() + 4U) + 1U);
    const auto sink = [](void* ctx, bytes_view b) noexcept -> status
    {
        auto* v = static_cast<std::vector<std::uint8_t>*>(ctx);
        v->insert(v->end(), b.data, b.data + b.size);
        return status::ok;
    };
    ASSERT_EQ(h.j.export_capture(clio::mutable_bytes{pbuf.data(), pbuf.size()},
                                 clio::mutable_bytes{fbuf.data(), fbuf.size()}, sink, &out),
              status::ok);
    ASSERT_GE(out.size(), 8U);
    EXPECT_EQ(std::memcmp(out.data(), "CLIOCAP1", 8), 0);
    std::size_t start = 8;
    std::uint32_t id = 0;
    for (std::size_t i = 8; i < out.size(); ++i)
    {
        if (out[i] == 0)
        {
            std::vector<std::uint8_t> rec(256);
            status st = status::ok;
            const std::size_t n = clio::wire::unframe_record(
                bytes_view{out.data() + start, i - start}, rec.data(), rec.size(), st);
            ASSERT_EQ(st, status::ok);
            rec.resize(n);
            EXPECT_EQ(rec, std::vector<std::uint8_t>(20U + id, static_cast<std::uint8_t>(id)));
            ++id;
            start = i + 1;
        }
    }
    EXPECT_EQ(id, 3U);
}

TEST(journal, emergency_append_requires_emergency_safe_backend)
{
    harness h(nor_options());
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    EXPECT_EQ(h.j.append_emergency(bv(payload(1, 30))), status::unsupported);

    auto o = nor_options();
    o.g.emergency_safe = true;
    harness e(o);
    ASSERT_EQ(e.j.format(e.cfg), status::ok);
    ASSERT_EQ(e.j.append_emergency(bv(payload(1, 30))), status::ok);
    EXPECT_TRUE(e.j.get_stats().has_durable);
    // Fill the current block: on flash the emergency path never erases.
    const auto erases = e.sim.erase_ops;
    status st = status::ok;
    int n = 0;
    while ((st = e.j.append_emergency(bv(payload(2, 60)))) == status::ok)
    {
        ++n;
    }
    EXPECT_EQ(st, status::no_space);
    EXPECT_EQ(e.sim.erase_ops, erases);
    EXPECT_GT(n, 0);
    EXPECT_EQ(e.j.append(bv(payload(3, 30))), status::ok); // normal path opens a new block
}

namespace
{
struct reentry
{
    jr::journal* j = nullptr;
    status seen = status::ok;
    bool fired = false;
};
void fault_during_program(void* ctx) noexcept
{
    auto* r = static_cast<reentry*>(ctx);
    if (!r->fired)
    {
        r->fired = true;
        const std::uint8_t b[4] = {1, 2, 3, 4};
        r->seen = r->j->append_emergency(bytes_view{b, 4});
    }
}
} // namespace

TEST(journal, emergency_append_refuses_to_interleave_with_interrupted_append)
{
    auto o = nor_options();
    o.g.emergency_safe = true;
    harness e(o);
    ASSERT_EQ(e.j.format(e.cfg), status::ok);
    reentry r{&e.j};
    e.sim.on_program = fault_during_program;
    e.sim.hook_ctx = &r;
    ASSERT_EQ(e.j.append(bv(payload(5, 30))), status::ok);
    EXPECT_TRUE(r.fired);
    EXPECT_EQ(r.seen, status::busy);
    EXPECT_EQ(e.sim.violations, 0U);
}

TEST(journal, block_device_backend_round_trip)
{
    harness h(sd_options(), 1024);
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    const std::uint32_t maxp = 700;
    for (std::uint32_t id = 0; id < 40; ++id)
    {
        ASSERT_EQ(h.j.append(bv(payload(id, maxp))), status::ok);
    }
    ASSERT_EQ(h.j.sync(), status::ok);
    jr::journal j2(h.sim);
    ASSERT_EQ(j2.mount(h.cfg), status::ok);
    std::vector<entry> got;
    std::vector<std::uint8_t> buf(j2.max_payload());
    jr::enumerate_summary sum{};
    ASSERT_EQ(j2.for_each(clio::mutable_bytes{buf.data(), buf.size()}, collect, &got, &sum),
              status::ok);
    ASSERT_FALSE(got.empty());
    EXPECT_EQ(sum.gaps, 0U);
    EXPECT_EQ(id_of(got.back()), 39U);
    for (const auto& g : got)
    {
        EXPECT_EQ(g.bytes, payload(id_of(g), maxp));
    }
    EXPECT_EQ(h.sim.violations, 0U);
    EXPECT_EQ(h.sim.erase_ops, 0U);
}

TEST(journal, written_is_not_durable_until_sync_on_cached_device)
{
    auto o = sd_options();
    o.write_cache = true;
    harness h(o, 512);
    ASSERT_EQ(h.j.format(h.cfg), status::ok); // format syncs
    ASSERT_EQ(h.j.append(bv(payload(1, 100))), status::ok);
    ASSERT_EQ(h.j.sync(), status::ok);
    ASSERT_EQ(h.j.append(bv(payload(2, 100))), status::ok);
    auto s = h.j.get_stats();
    EXPECT_EQ(s.written, 2U);
    EXPECT_EQ(s.last_written_sequence, 1U);
    EXPECT_EQ(s.durable_sequence, 0U);
    h.sim.power_cycle(); // cache lost
    jr::journal j2(h.sim);
    ASSERT_EQ(j2.mount(h.cfg), status::ok);
    std::vector<entry> got;
    std::vector<std::uint8_t> buf(j2.max_payload());
    ASSERT_EQ(j2.for_each(clio::mutable_bytes{buf.data(), buf.size()}, collect, &got), status::ok);
    ASSERT_EQ(got.size(), 1U);
    EXPECT_EQ(id_of(got[0]), 1U);
}
