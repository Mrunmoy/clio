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

TEST(journal, open_block_erase_or_header_failure_preserves_history_and_bseq)
{
    harness h2(nor_options(4));
    ASSERT_EQ(h2.j.format(h2.cfg), status::ok);
    const std::uint32_t initial_erases = h2.sim.erase_ops;
    std::uint32_t written = 0;
    // With erase_size=512, header=32, 60-byte payload footprint=align(84,8)+8=96:
    // 5 records fit in block 0 (32 + 5*96 = 512).
    for (std::uint32_t i = 0; i < 5; ++i)
    {
        const std::vector<std::uint8_t> p(60, static_cast<std::uint8_t>(i + 1U));
        ASSERT_EQ(h2.j.append(bv(p)), status::ok);
        ++written;
    }
    ASSERT_EQ(h2.sim.erase_ops, initial_erases);

    // 1) Fail erase() when opening block 1.
    const std::vector<std::uint8_t> next_p(60, 0x5AU);
    h2.sim.erase_budget = 0;
    EXPECT_EQ(h2.j.append(bv(next_p)), status::io_error);
    h2.sim.power_cycle();
    // Prior records in block 0 MUST still be readable (m_cur_open was not cleared).
    auto recs = h2.records();
    ASSERT_EQ(recs.size(), written);
    EXPECT_EQ(recs.back().info.block_sequence, 1U);

    // 2) Fail program_stream() of block 1's header after erase succeeds.
    h2.sim.program_budget = 4; // cut inside the 32-byte block header
    EXPECT_EQ(h2.j.append(bv(next_p)), status::io_error);
    h2.sim.power_cycle();
    // Prior records in block 0 MUST still be readable.
    recs = h2.records();
    ASSERT_EQ(recs.size(), written);

    // 3) Next append succeeds and opens block 1 with contiguous block_sequence == 2 (not skipped!).
    ASSERT_EQ(h2.j.append(bv(next_p)), status::ok);
    recs = h2.records();
    ASSERT_EQ(recs.size(), written + 1U);
    EXPECT_EQ(recs.back().info.block_sequence, 2U);
    EXPECT_EQ(h2.sim.violations, 0U);
}

TEST(journal, format_and_clear_do_not_double_erase_block_zero)
{
    harness h(nor_options(4));
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    EXPECT_EQ(h.sim.erase_ops, 4U);
    for (std::size_t i = 0; i < 4; ++i)
    {
        EXPECT_EQ(h.sim.wear[i], 1U) << "block " << i;
    }
    ASSERT_EQ(h.j.clear(), status::ok);
    EXPECT_EQ(h.sim.erase_ops, 8U);
    for (std::size_t i = 0; i < 4; ++i)
    {
        EXPECT_EQ(h.sim.wear[i], 2U) << "block " << i;
    }
}

TEST(journal, emergency_append_returns_no_space_on_full_block_device)
{
    auto o = sd_options();
    o.g.emergency_safe = true;
    harness e(o, 1024);
    ASSERT_EQ(e.j.format(e.cfg), status::ok);
    const std::uint32_t erases_before = e.j.get_stats().erases;
    status st = status::ok;
    int n = 0;
    while ((st = e.j.append_emergency(bv(payload(static_cast<std::uint32_t>(n), 500)))) ==
           status::ok)
    {
        ++n;
    }
    EXPECT_EQ(st, status::no_space);
    EXPECT_GT(n, 0);
    // Must not have wiped a new block in fault context.
    EXPECT_EQ(e.j.get_stats().erases, erases_before);
    EXPECT_EQ(e.sim.violations, 0U);
}

TEST(journal, export_capture_validates_before_writing_magic)
{
    harness h(nor_options());
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> pbuf(512);
    std::vector<std::uint8_t> fbuf(1024);
    const auto sink = [](void* ctx, bytes_view b) noexcept -> status
    {
        auto* v = static_cast<std::vector<std::uint8_t>*>(ctx);
        v->insert(v->end(), b.data, b.data + b.size);
        return status::ok;
    };

    // Unmounted: must return detached and write 0 bytes to sink.
    EXPECT_EQ(h.j.export_capture(clio::mutable_bytes{pbuf.data(), pbuf.size()},
                                 clio::mutable_bytes{fbuf.data(), fbuf.size()}, sink, &out),
              status::detached);
    EXPECT_TRUE(out.empty());

    // Mounted with too-small payload_buf: must return invalid_argument and write 0 bytes to sink.
    ASSERT_EQ(h.j.format(h.cfg), status::ok);
    EXPECT_EQ(h.j.export_capture(clio::mutable_bytes{pbuf.data(), 4},
                                 clio::mutable_bytes{fbuf.data(), fbuf.size()}, sink, &out),
              status::invalid_argument);
    EXPECT_TRUE(out.empty());
    EXPECT_EQ(h.j.export_capture(clio::mutable_bytes{nullptr, h.j.max_payload()},
                                 clio::mutable_bytes{fbuf.data(), fbuf.size()}, sink, &out),
              status::invalid_argument);
    EXPECT_TRUE(out.empty());
}

namespace
{
class hook_storage final : public clio::journal::storage
{
public:
    explicit hook_storage(sim_storage& inner)
        : m_inner(inner)
    {
    }
    [[nodiscard]] geometry geom() const noexcept override
    {
        return m_inner.geom();
    }
    status read(std::uint32_t addr, void* dst, std::size_t n) noexcept override
    {
        if (on_read != nullptr)
        {
            on_read(ctx);
        }
        return m_inner.read(addr, dst, n);
    }
    status program(std::uint32_t addr, const void* src, std::size_t n) noexcept override
    {
        if (on_program != nullptr)
        {
            on_program(ctx);
        }
        return m_inner.program(addr, src, n);
    }
    status erase(std::uint32_t block_addr) noexcept override
    {
        if (on_erase != nullptr)
        {
            on_erase(ctx);
        }
        return m_inner.erase(block_addr);
    }
    status sync() noexcept override
    {
        if (on_sync != nullptr)
        {
            on_sync(ctx);
        }
        return m_inner.sync();
    }

    void (*on_read)(void*) noexcept = nullptr;
    void (*on_program)(void*) noexcept = nullptr;
    void (*on_erase)(void*) noexcept = nullptr;
    void (*on_sync)(void*) noexcept = nullptr;
    void* ctx = nullptr;

private:
    sim_storage& m_inner;
};
} // namespace

TEST(journal, busy_guard_protects_format_clear_mount_and_sync)
{
    auto o = nor_options();
    o.g.emergency_safe = true;
    sim_storage sim(o);
    hook_storage hs(sim);
    jr::journal j(hs);
    std::vector<std::uint8_t> scratch(64);
    jr::config cfg{};
    cfg.scratch = clio::mutable_bytes{scratch.data(), scratch.size()};

    // 1) Interrupt format() during erase.
    reentry r_fmt{&j};
    hs.ctx = &r_fmt;
    hs.on_erase = fault_during_program;
    ASSERT_EQ(j.format(cfg), status::ok);
    EXPECT_TRUE(r_fmt.fired);
    EXPECT_EQ(r_fmt.seen, status::busy);
    hs.on_erase = nullptr;

    // 2) Interrupt sync().
    ASSERT_EQ(j.append(bv(payload(1, 20))), status::ok);
    reentry r_sync{&j};
    hs.ctx = &r_sync;
    hs.on_sync = fault_during_program;
    ASSERT_EQ(j.sync(), status::ok);
    EXPECT_TRUE(r_sync.fired);
    EXPECT_EQ(r_sync.seen, status::busy);
    hs.on_sync = nullptr;

    // 3) Interrupt clear() during erase.
    reentry r_clr{&j};
    hs.ctx = &r_clr;
    hs.on_erase = fault_during_program;
    ASSERT_EQ(j.clear(), status::ok);
    EXPECT_TRUE(r_clr.fired);
    EXPECT_EQ(r_clr.seen, status::busy);
    hs.on_erase = nullptr;

    // 4) Interrupt mount() during read.
    reentry r_mnt{&j};
    hs.ctx = &r_mnt;
    hs.on_read = fault_during_program;
    ASSERT_EQ(j.mount(cfg), status::ok);
    EXPECT_TRUE(r_mnt.fired);
    EXPECT_EQ(r_mnt.seen, status::busy);
    hs.on_read = nullptr;
}

namespace
{

void wr16(std::uint8_t* p, std::uint16_t v)
{
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8U);
}

void wr32(std::uint8_t* p, std::uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i)
    {
        p[i] = static_cast<std::uint8_t>(v >> (8U * i));
    }
}

void seed_block_header(sim_storage& sim, std::uint32_t block_idx, std::uint32_t journal_id,
                       std::uint32_t block_seq, std::uint32_t first_seq)
{
    const auto g = sim.geom();
    std::uint8_t h[jr::k_block_header_size]{};
    wr32(h + 0, jr::k_block_magic);
    wr16(h + 4, jr::k_layout_version);
    wr16(h + 6, static_cast<std::uint16_t>(jr::k_block_header_size));
    wr32(h + 8, journal_id);
    wr32(h + 12, block_seq);
    wr32(h + 16, first_seq);
    wr32(h + 20, g.erase_size);
    wr32(h + 24, g.program_size);
    wr32(h + 28, clio::wire::crc32(h, 28));
    ASSERT_EQ(sim.program(block_idx * g.erase_size, h, sizeof h), status::ok);
}

} // namespace

TEST(journal, sequence_and_block_wraparound_across_uint32_max)
{
    harness h(nor_options(6));
    h.cfg.journal_id = 0x12345678U;
    constexpr std::uint32_t k_start_bseq = 0xFFFFFFFDU;
    constexpr std::uint32_t k_start_rseq = 0xFFFFFFFAU;
    seed_block_header(h.sim, 0, h.cfg.journal_id, k_start_bseq, k_start_rseq);

    ASSERT_EQ(h.j.mount(h.cfg), status::ok);
    EXPECT_EQ(h.j.get_stats().next_sequence, k_start_rseq);

    // ~80-byte payloads -> ~4 records per 512B block, so 48 records span ~12 blocks,
    // crossing both record_seq 0xFFFFFFFF -> 0 and block_seq 0xFFFFFFFF -> 0 (plus full ring wrap).
    constexpr std::uint32_t k_count = 48;
    constexpr std::uint32_t k_maxp = 80;
    bool saw_rseq_max = false;
    bool saw_rseq_zero = false;
    bool saw_bseq_max = false;
    bool saw_bseq_zero = false;

    for (std::uint32_t i = 0; i < k_count; ++i)
    {
        const std::uint32_t expected_seq = k_start_rseq + i;
        ASSERT_EQ(h.j.append(bv(payload(expected_seq, k_maxp))), status::ok) << i;
        ASSERT_EQ(h.j.sync(), status::ok);
        const auto st = h.j.get_stats();
        EXPECT_TRUE(st.has_written);
        EXPECT_TRUE(st.has_durable);
        EXPECT_EQ(st.last_written_sequence, expected_seq);
        EXPECT_EQ(st.durable_sequence, expected_seq);
        EXPECT_EQ(st.next_sequence, expected_seq + 1U);

        // Remount from scratch on every step around the wrap boundaries and verify order + CRC.
        if (i < 24 || i == k_count - 1U)
        {
            jr::journal fresh(h.sim);
            ASSERT_EQ(fresh.mount(h.cfg), status::ok) << i;
            EXPECT_EQ(fresh.get_stats().next_sequence, expected_seq + 1U);

            std::vector<entry> recs;
            std::vector<std::uint8_t> buf(fresh.max_payload());
            jr::enumerate_summary sum{};
            ASSERT_EQ(
                fresh.for_each(clio::mutable_bytes{buf.data(), buf.size()}, collect, &recs, &sum),
                status::ok);
            ASSERT_FALSE(recs.empty());
            EXPECT_EQ(sum.gaps, 0U) << i;
            EXPECT_EQ(sum.incomplete, 0U) << i;
            EXPECT_EQ(recs.back().info.sequence, expected_seq);

            for (std::size_t k = 0; k < recs.size(); ++k)
            {
                const std::uint32_t s = recs[k].info.sequence;
                EXPECT_EQ(recs[k].bytes, payload(s, k_maxp));
                if (s == 0xFFFFFFFFU)
                {
                    saw_rseq_max = true;
                }
                if (s == 0x00000000U)
                {
                    saw_rseq_zero = true;
                }
                if (recs[k].info.block_sequence == 0xFFFFFFFFU)
                {
                    saw_bseq_max = true;
                }
                if (recs[k].info.block_sequence == 0x00000000U)
                {
                    saw_bseq_zero = true;
                }
                if (k > 0)
                {
                    EXPECT_EQ(s, recs[k - 1].info.sequence + 1U);
                    const auto bdiff = static_cast<std::int32_t>(recs[k].info.block_sequence -
                                                                 recs[k - 1].info.block_sequence);
                    EXPECT_GE(bdiff, 0);
                    EXPECT_LE(bdiff, 1);
                }
            }
        }
    }

    EXPECT_TRUE(saw_rseq_max);
    EXPECT_TRUE(saw_rseq_zero);
    EXPECT_TRUE(saw_bseq_max);
    EXPECT_TRUE(saw_bseq_zero);
    EXPECT_EQ(h.sim.violations, 0U);
}

TEST(journal, power_loss_and_torn_writes_across_wrap_boundary)
{
    // Pre-seed at block_seq = 0xFFFFFFFE, record_seq = 0xFFFFFFFC so the very next few records
    // cross both record_seq 0xFFFFFFFF -> 0 and block_seq 0xFFFFFFFF -> 0.
    constexpr std::uint32_t k_journal_id = 0xCAFEBABEU;
    constexpr std::uint32_t k_start_bseq = 0xFFFFFFFEU;
    constexpr std::uint32_t k_start_rseq = 0xFFFFFFFCU;
    constexpr std::uint32_t k_maxp = 96;

    // Build a clean baseline up to the block 0xFFFFFFFF boundary, then test torn writes at
    // multiple byte budgets spanning record header, payload, commit marker, and block 0x00000000
    // opening.
    const std::int64_t budgets[] = {0, 4, 12, 24, 48, 80, 110, 125};
    for (std::uint32_t pre_records : {3U, 5U, 8U, 10U})
    {
        for (std::int64_t cut_budget : budgets)
        {
            harness base(nor_options(6));
            base.cfg.journal_id = k_journal_id;
            seed_block_header(base.sim, 0, k_journal_id, k_start_bseq, k_start_rseq);
            ASSERT_EQ(base.j.mount(base.cfg), status::ok);

            std::uint32_t next_id = k_start_rseq;
            for (std::uint32_t i = 0; i < pre_records; ++i)
            {
                ASSERT_EQ(base.j.append(bv(payload(next_id, k_maxp))), status::ok);
                ++next_id;
            }
            ASSERT_EQ(base.j.sync(), status::ok);
            const std::uint32_t durable_last = next_id - 1U;

            // Inject power cut during the next append (which may cross 0xFFFFFFFF -> 0 for
            // record_seq and/or open block_seq 0xFFFFFFFF or 0x00000000).
            base.sim.program_budget = cut_budget;
            const status st = base.j.append(bv(payload(next_id, k_maxp)));
            const bool cut_happened = (st != status::ok);

            base.sim.power_cycle();
            jr::journal recovered(base.sim);
            ASSERT_EQ(recovered.mount(base.cfg), status::ok)
                << "pre=" << pre_records << " budget=" << cut_budget;

            std::vector<entry> recs;
            std::vector<std::uint8_t> buf(recovered.max_payload());
            jr::enumerate_summary sum{};
            ASSERT_EQ(recovered.for_each(clio::mutable_bytes{buf.data(), buf.size()}, collect,
                                         &recs, &sum),
                      status::ok);
            EXPECT_EQ(sum.gaps, 0U) << "pre=" << pre_records << " budget=" << cut_budget;
            ASSERT_FALSE(recs.empty());
            // Every durable record before the cut must survive intact.
            bool found_durable_last = false;
            for (std::size_t k = 0; k < recs.size(); ++k)
            {
                const std::uint32_t s = recs[k].info.sequence;
                EXPECT_EQ(recs[k].bytes, payload(s, k_maxp));
                if (s == durable_last)
                {
                    found_durable_last = true;
                }
                if (k > 0)
                {
                    EXPECT_EQ(s, recs[k - 1].info.sequence + 1U);
                }
            }
            EXPECT_TRUE(found_durable_last) << "pre=" << pre_records << " budget=" << cut_budget;

            // After recovery, appending more records across further wrap transitions must work
            // cleanly with zero NOR violations.
            const std::uint32_t resume_seq = recovered.get_stats().next_sequence;
            for (std::uint32_t j = 0; j < 6; ++j)
            {
                const std::uint32_t s = resume_seq + j;
                ASSERT_EQ(recovered.append(bv(payload(s, k_maxp))), status::ok)
                    << "pre=" << pre_records << " budget=" << cut_budget << " j=" << j
                    << " cut=" << cut_happened;
            }
            ASSERT_EQ(recovered.sync(), status::ok);

            jr::journal verify(base.sim);
            ASSERT_EQ(verify.mount(base.cfg), status::ok);
            recs.clear();
            sum = {};
            ASSERT_EQ(
                verify.for_each(clio::mutable_bytes{buf.data(), buf.size()}, collect, &recs, &sum),
                status::ok);
            ASSERT_FALSE(recs.empty());
            EXPECT_EQ(recs.back().info.sequence, resume_seq + 5U);
            for (const auto& e : recs)
            {
                EXPECT_EQ(e.bytes, payload(e.info.sequence, k_maxp));
            }
            EXPECT_EQ(base.sim.violations, 0U);
        }
    }
}

