// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/core/wire.hpp"
#include "fr_test_util.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <random>

using namespace fr_test;
using clio::bytes_view;
using clio::level;
using clio::status;

namespace
{

std::vector<std::uint8_t> payload_of(std::uint32_t tag, std::size_t len)
{
    std::vector<std::uint8_t> v(len);
    for (std::size_t i = 0; i < len; ++i)
    {
        v[i] = static_cast<std::uint8_t>((tag * 131U) + (i * 7U) + (i >> 8U));
    }
    return v;
}

bytes_view bv(const std::vector<std::uint8_t>& v)
{
    return bytes_view{v.data(), v.size()};
}

// Independent model. Placement rule (docs/FLIGHT_RECORDER.md): a record goes at the write
// offset if it fits before the end of the data area, otherwise at offset 0 (overwrite) or is
// rejected (drop-newest). A record survives until a later reservation overlaps its bytes.
class model
{
public:
    struct rec
    {
        std::uint32_t seq;
        std::uint32_t begin;
        std::uint32_t end;
        std::vector<std::uint8_t> payload;
    };
    struct pending
    {
        std::uint32_t seq;
        std::uint32_t begin;
        std::uint32_t end;
        bool lapped = false;
        std::vector<std::uint8_t> payload;
    };

    model(std::uint32_t cap, fr::policy p)
        : m_cap(cap)
        , m_policy(p)
    {
    }

    // Returns false if the reservation is rejected.
    bool reserve(std::size_t len, pending& out)
    {
        const std::uint32_t foot = static_cast<std::uint32_t>((16U + len + 3U) / 4U * 4U);
        if (len == 0 || foot > m_cap)
        {
            ++dropped;
            return false;
        }
        std::uint32_t at = m_head;
        if (m_head + foot > m_cap)
        {
            if (m_policy == fr::policy::drop_newest || !m_open.empty())
            {
                ++dropped;
                return false;
            }
            at = 0;
        }
        const std::uint32_t end = at + foot;
        const auto hit = [&](std::uint32_t b, std::uint32_t e) { return b < end && at < e; };
        const auto before = live.size();
        std::erase_if(live, [&](const rec& r) { return hit(r.begin, r.end); });
        overwritten += before - live.size();
        m_head = end;
        out = pending{m_seq++, at, end, false, {}};
        return true;
    }
    void open(pending* p)
    {
        m_open.push_back(p);
    }
    bool commit(pending& p)
    {
        std::erase(m_open, &p);
        if (p.lapped)
        {
            ++failed;
            return false;
        }
        live.push_back(rec{p.seq, p.begin, p.end, p.payload});
        ++committed;
        return true;
    }
    void abort(pending& p)
    {
        std::erase(m_open, &p);
        ++failed;
    }
    [[nodiscard]] std::vector<decoded> expected() const
    {
        std::vector<rec> v(live.begin(), live.end());
        std::sort(v.begin(), v.end(), [](const rec& a, const rec& b) { return a.seq < b.seq; });
        std::vector<decoded> out;
        for (const auto& r : v)
        {
            out.push_back(decoded{r.seq, r.payload});
        }
        return out;
    }

    std::deque<rec> live;
    std::uint64_t committed = 0;
    std::uint64_t dropped = 0;
    std::uint64_t failed = 0;
    std::uint64_t overwritten = 0;

private:
    std::uint32_t m_cap;
    fr::policy m_policy;
    std::uint32_t m_head = 0;
    std::uint32_t m_seq = 0;
    std::vector<pending*> m_open;
};

void run_model_campaign(std::uint32_t seed, fr::policy pol, std::size_t region_bytes,
                        int operations)
{
    region_buffer region(region_bytes);
    fr::recorder rec;
    fr::config cfg{};
    cfg.overflow = pol;
    cfg.nonce = seed;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);
    model m(rec.capacity(), pol);

    std::mt19937 rng(seed);
    const std::size_t max_len = rec.capacity() / 3U;
    std::uniform_int_distribution<std::size_t> small(1, 48);
    std::uniform_int_distribution<std::size_t> large(1, max_len);
    std::uniform_int_distribution<int> op(0, 99);

    // At most one interrupted reservation is open at a time; its bytes are written before other
    // producers run, as on a preempted producer that finished copying but not committing.
    bool have_open = false;
    fr::reservation open_r{};
    model::pending open_m{};
    std::uint32_t tag = 0;

    for (int i = 0; i < operations; ++i)
    {
        const int o = op(rng);
        const std::size_t len = (o % 5 == 0) ? large(rng) : small(rng);
        if (o < 80)
        {
            const auto p = payload_of(++tag, len);
            model::pending mp{};
            const bool accepted = m.reserve(len, mp);
            const status st = rec.append(bv(p));
            ASSERT_EQ(accepted, st == status::ok) << "op " << i;
            if (accepted)
            {
                mp.payload = p;
                ASSERT_TRUE(m.commit(mp));
            }
        }
        else if (o < 90 && !have_open)
        {
            const auto p = payload_of(++tag, len);
            const bool accepted = m.reserve(len, open_m);
            fr::reservation r{};
            const status st = rec.reserve(len, r);
            ASSERT_EQ(accepted, st == status::ok);
            if (accepted)
            {
                ASSERT_EQ(rec.write(r, p.data(), p.size()), status::ok);
                open_m.payload = p;
                open_r = r;
                have_open = true;
                m.open(&open_m);
            }
        }
        else if (have_open)
        {
            if (o < 96)
            {
                const bool model_ok = m.commit(open_m);
                const status st = rec.commit(open_r);
                ASSERT_EQ(model_ok, st == status::ok) << "commit op " << i;
            }
            else
            {
                m.abort(open_m);
                rec.abort(open_r);
            }
            have_open = false;
        }
    }
    if (have_open)
    {
        m.abort(open_m);
        rec.abort(open_r);
    }
    ASSERT_TRUE(rec.freeze());

    const auto d = decode(region.view());
    ASSERT_EQ(d.st, status::ok);
    EXPECT_EQ(d.summary.corrupt, 0U);
    EXPECT_EQ(d.records, m.expected());
    const auto s = rec.get_stats();
    EXPECT_EQ(s.committed, m.committed);
    EXPECT_EQ(s.dropped, m.dropped);
    EXPECT_EQ(s.failed_commits, m.failed);
    EXPECT_EQ(s.committed - d.summary.records, m.overwritten);
    EXPECT_EQ(s.in_flight, 0U);
}

} // namespace

TEST(flight_recorder, layout_is_documented_little_endian)
{
    region_buffer region(fr::region_size(256));
    fr::recorder rec;
    fr::config cfg{};
    const std::uint8_t build[5] = {1, 2, 3, 4, 5};
    cfg.boot_id = 0x1122334455667788ULL;
    cfg.build_id = bytes_view{build, sizeof(build)};
    cfg.clock.frequency_hz = 168000000;
    cfg.clock.id = 3;
    cfg.trigger_level = level::error;
    cfg.post_trigger_records = 9;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);
    const std::uint8_t* b = region.data();
    EXPECT_EQ(std::memcmp(b, "CLFR", 4), 0);
    EXPECT_EQ(b[4] | (b[5] << 8), 1);
    EXPECT_EQ(b[6] | (b[7] << 8), 96);
    EXPECT_EQ(rd32(b + 8), 256U);
    EXPECT_EQ(rd32(b + 16), 0x55667788U);
    EXPECT_EQ(rd32(b + 20), 0x11223344U);
    EXPECT_EQ(b[25], static_cast<std::uint8_t>(level::error));
    EXPECT_EQ(b[26], 5);
    EXPECT_EQ(b[30], 3);
    EXPECT_EQ(b[60], 3);
    EXPECT_EQ(rd32(b + 64), 168000000U);
    EXPECT_EQ(rd32(b + 76), 9U);
    EXPECT_EQ(rd32(b + 92), ref_crc32(b, 92));
    EXPECT_EQ(std::memcmp(b, b + 96, 96), 0);

    const std::uint8_t payload[6] = {9, 8, 7, 6, 5, 4};
    ASSERT_EQ(rec.append(bytes_view{payload, 6}, level::info), status::ok);
    const std::uint8_t* r = b + 240;
    EXPECT_EQ(r[0], 'C');
    EXPECT_EQ(rd32(r) >> 8U, 0U);
    EXPECT_EQ(rd32(r + 4), 0U);
    EXPECT_EQ(rd32(r + 8), 6U);
    const std::uint32_t nonce = rd32(b + 12);
    std::uint32_t crc = ref_crc32(r + 4, 8, nonce);
    crc = ref_crc32(payload, 6, crc);
    EXPECT_EQ(rd32(r + 12), crc);
    EXPECT_EQ(std::memcmp(r + 16, payload, 6), 0);
    // Next record starts on the following 4-byte boundary (16 + 6 -> 24).
    ASSERT_EQ(rec.append(bytes_view{payload, 1}, level::info), status::ok);
    EXPECT_EQ(b[240 + 24], 'C');
    EXPECT_EQ(rd32(b + 240 + 24) >> 8U, 1U);
    EXPECT_EQ(rd32(b + 192) & 0xFFFFFFU, (24U + 20U) / 4U);
}

TEST(flight_recorder, rejects_bad_arguments)
{
    region_buffer region(fr::region_size(128));
    fr::recorder rec;
    fr::config cfg{};
    EXPECT_EQ(rec.format(clio::mutable_bytes{region.data() + 4, 200}, cfg),
              status::invalid_argument);
    EXPECT_EQ(rec.format(clio::mutable_bytes{region.data(), 100}, cfg), status::invalid_argument);
    std::uint8_t big[33] = {};
    cfg.build_id = bytes_view{big, 33};
    EXPECT_EQ(rec.format(region.bytes(), cfg), status::invalid_argument);
    EXPECT_EQ(rec.append(bytes_view{big, 1}), status::detached);
    cfg.build_id = {};
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);
    EXPECT_EQ(rec.append(bytes_view{big, 0}), status::invalid_argument);
    std::vector<std::uint8_t> huge(rec.capacity() - 15U);
    EXPECT_EQ(rec.append(bv(huge)), status::no_space);
    huge.pop_back();
    EXPECT_EQ(rec.append(bv(huge)), status::ok);
    EXPECT_EQ(rec.get_stats().dropped, 1U);
}

TEST(flight_recorder, model_overwrite_random_seeds)
{
    for (std::uint32_t seed : {1U, 2U, 3U, 42U, 1234U, 99991U})
    {
        SCOPED_TRACE(seed);
        run_model_campaign(seed, fr::policy::overwrite_oldest, fr::region_size(1024), 4000);
        run_model_campaign(seed + 100U, fr::policy::overwrite_oldest, fr::region_size(4100), 4000);
    }
}

TEST(flight_recorder, model_drop_newest_random_seeds)
{
    for (std::uint32_t seed : {5U, 6U, 7U, 8U})
    {
        SCOPED_TRACE(seed);
        run_model_campaign(seed, fr::policy::drop_newest, fr::region_size(2048), 400);
    }
}

TEST(flight_recorder, wraparound_variable_sizes_keeps_newest)
{
    region_buffer region(fr::region_size(200));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);
    // Sizes chosen so records straddle the end and force wrap to offset 0.
    const std::size_t sizes[] = {30, 5, 61, 17, 40, 3, 70, 12, 33, 50, 1, 64};
    for (std::uint32_t i = 0; i < 12; ++i)
    {
        ASSERT_EQ(rec.append(bv(payload_of(i, sizes[i]))), status::ok);
    }
    (void)rec.freeze();
    const auto d = decode(region.view());
    ASSERT_EQ(d.st, status::ok);
    ASSERT_FALSE(d.records.empty());
    EXPECT_EQ(d.records.back().sequence, 11U);
    EXPECT_EQ(d.records.back().payload, payload_of(11, 64));
    for (std::size_t i = 1; i < d.records.size(); ++i)
    {
        EXPECT_LT(d.records[i - 1].sequence, d.records[i].sequence);
        EXPECT_EQ(d.records[i].payload,
                  payload_of(d.records[i].sequence, sizes[d.records[i].sequence]));
    }
}

TEST(flight_recorder, severity_trigger_with_post_trigger_window)
{
    region_buffer region(fr::region_size(4096));
    fr::recorder rec;
    fr::config cfg{};
    cfg.trigger_level = level::error;
    cfg.post_trigger_records = 3;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);
    const auto p = payload_of(1, 10);
    for (int i = 0; i < 5; ++i)
    {
        ASSERT_EQ(rec.append(bv(p), level::warning), status::ok);
    }
    ASSERT_EQ(rec.append(bv(p), level::error), status::ok); // seq 5 triggers
    EXPECT_FALSE(rec.frozen());
    ASSERT_EQ(rec.append(bv(p), level::critical), status::ok); // repeated trigger, ignored
    ASSERT_EQ(rec.append(bv(p), level::info), status::ok);
    EXPECT_FALSE(rec.frozen());
    ASSERT_EQ(rec.append(bv(p), level::info), status::ok); // third post-trigger record
    EXPECT_TRUE(rec.frozen());
    EXPECT_EQ(rec.append(bv(p), level::info), status::disabled);
    const auto s = rec.get_stats();
    EXPECT_EQ(s.reason, fr::trigger_reason::severity);
    EXPECT_EQ(s.freeze_cause, fr::trigger_reason::severity);
    EXPECT_EQ(s.trigger_sequence, 5U);
    EXPECT_EQ(s.trigger_level, static_cast<std::uint8_t>(level::error));
    EXPECT_EQ(s.triggers, 2U);
    EXPECT_EQ(s.committed, 9U);
    EXPECT_EQ(s.dropped, 1U);
    const auto d = decode(region.view());
    ASSERT_EQ(d.records.size(), 9U);
    EXPECT_EQ(d.records.back().sequence, 8U);
}

TEST(flight_recorder, severity_taken_from_clio_record_header)
{
    region_buffer region(fr::region_size(1024));
    fr::recorder rec;
    fr::config cfg{};
    cfg.trigger_level = level::critical;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);
    std::uint8_t buf[32];
    clio::wire::writer w(buf, sizeof(buf));
    clio::wire::header h{};
    h.lvl = static_cast<std::uint8_t>(level::error);
    clio::wire::write_header(w, h);
    ASSERT_EQ(rec.append(bytes_view{buf, w.size()}), status::ok);
    EXPECT_FALSE(rec.frozen());
    buf[2] = static_cast<std::uint8_t>(level::alert);
    ASSERT_EQ(rec.append(bytes_view{buf, w.size()}), status::ok);
    EXPECT_TRUE(rec.frozen());
    // Bytes that are not a Clio record never trigger.
    region_buffer r2(fr::region_size(1024));
    ASSERT_EQ(rec.format(r2.bytes(), cfg), status::ok);
    buf[0] = 0;
    ASSERT_EQ(rec.append(bytes_view{buf, w.size()}), status::ok);
    EXPECT_FALSE(rec.frozen());
}

TEST(flight_recorder, fault_freeze_inside_window_freezes_immediately)
{
    region_buffer region(fr::region_size(4096));
    fr::recorder rec;
    fr::config cfg{};
    cfg.post_trigger_records = 100;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);
    const auto p = payload_of(3, 20);
    ASSERT_EQ(rec.append(bv(p)), status::ok);
    ASSERT_EQ(rec.trigger(77), status::ok);
    ASSERT_EQ(rec.append(bv(p)), status::ok);
    EXPECT_FALSE(rec.frozen());
    rec.freeze_from_fault(0xDEAD);
    EXPECT_TRUE(rec.frozen());
    rec.freeze_from_fault(0xBEEF); // repeated: counted, no change
    EXPECT_EQ(rec.trigger(5), status::disabled);
    const auto s = rec.get_stats();
    EXPECT_EQ(s.reason, fr::trigger_reason::application);
    EXPECT_EQ(s.trigger_code, 77U);
    EXPECT_EQ(s.trigger_sequence, 1U);
    EXPECT_EQ(s.freeze_cause, fr::trigger_reason::fault);
    EXPECT_EQ(s.triggers, 3U);
    EXPECT_EQ(s.freeze_sequence, 2U);
}

TEST(flight_recorder, application_trigger_without_window_and_manual_freeze)
{
    region_buffer region(fr::region_size(512));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);
    ASSERT_EQ(rec.trigger(42), status::ok);
    EXPECT_TRUE(rec.frozen());
    EXPECT_FALSE(rec.freeze());
    EXPECT_EQ(rec.get_stats().reason, fr::trigger_reason::application);
    EXPECT_EQ(rec.get_stats().trigger_code, 42U);

    ASSERT_EQ(rec.clear(2), status::ok);
    EXPECT_FALSE(rec.frozen());
    EXPECT_TRUE(rec.freeze(fr::trigger_reason::manual, 9));
    EXPECT_EQ(rec.get_stats().reason, fr::trigger_reason::manual);
    EXPECT_EQ(rec.get_stats().freeze_cause, fr::trigger_reason::manual);
}

TEST(flight_recorder, snapshot_requires_frozen_region)
{
    region_buffer region(fr::region_size(512));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);
    const auto p = payload_of(4, 33);
    ASSERT_EQ(rec.append(bv(p)), status::ok);
    std::vector<std::uint8_t> out(fr::region_size(512));
    std::size_t n = 0;
    EXPECT_EQ(rec.snapshot(clio::mutable_bytes{out.data(), out.size()}, n), status::busy);
    (void)rec.freeze();
    EXPECT_EQ(rec.snapshot(clio::mutable_bytes{out.data(), 10}, n), status::no_space);
    ASSERT_EQ(rec.snapshot(clio::mutable_bytes{out.data(), out.size()}, n), status::ok);
    EXPECT_EQ(n, fr::region_size(512));
    const auto d = decode(bytes_view{out.data(), n});
    ASSERT_EQ(d.records.size(), 1U);
    EXPECT_EQ(d.records[0].payload, p);
}

TEST(flight_recorder, drop_newest_keeps_oldest)
{
    region_buffer region(fr::region_size(160));
    fr::recorder rec;
    fr::config cfg{};
    cfg.overflow = fr::policy::drop_newest;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);
    int ok = 0;
    for (std::uint32_t i = 0; i < 10; ++i)
    {
        ok += rec.append(bv(payload_of(i, 24))) == status::ok ? 1 : 0;
    }
    EXPECT_EQ(ok, 4); // 4 * 40 bytes = 160
    EXPECT_EQ(rec.get_stats().dropped, 6U);
    (void)rec.freeze();
    const auto d = decode(region.view());
    ASSERT_EQ(d.records.size(), 4U);
    EXPECT_EQ(d.records[0].sequence, 0U);
    EXPECT_EQ(d.records[3].payload, payload_of(3, 24));
}

namespace
{
struct counting_cs
{
    int depth = 0;
    int enters = 0;
    int max_depth = 0;
};
std::uint32_t cs_enter(void* ctx) noexcept
{
    auto* c = static_cast<counting_cs*>(ctx);
    ++c->enters;
    c->max_depth = std::max(c->max_depth, ++c->depth);
    return 0x55;
}
void cs_exit(void* ctx, std::uint32_t s) noexcept
{
    auto* c = static_cast<counting_cs*>(ctx);
    --c->depth;
    EXPECT_EQ(s, 0x55U);
}
} // namespace

TEST(flight_recorder, critical_section_policy_is_used_and_balanced)
{
    counting_cs c;
    clio::critical_section cs{cs_enter, cs_exit, &c};
    region_buffer region(fr::region_size(300));
    fr::recorder rec;
    fr::config cfg{};
    cfg.cs = &cs;
    ASSERT_EQ(rec.format(region.bytes(), cfg), status::ok);
    for (std::uint32_t i = 0; i < 50; ++i)
    {
        ASSERT_EQ(rec.append(bv(payload_of(i, 1 + i % 37))), status::ok);
    }
    rec.freeze_from_fault(1);
    EXPECT_GT(c.enters, 50);
    EXPECT_EQ(c.depth, 0);
    EXPECT_EQ(c.max_depth, 1);
    const auto d = decode(region.view());
    ASSERT_FALSE(d.records.empty());
    EXPECT_EQ(d.records.back().sequence, 49U);
}

TEST(flight_recorder, snapshot_returns_busy_while_producers_in_flight)
{
    region_buffer region(fr::region_size(512));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);

    fr::reservation r{};
    ASSERT_EQ(rec.reserve(16, r), status::ok);
    const std::vector<std::uint8_t> p = payload_of(9, 16);
    ASSERT_EQ(rec.write(r, p.data(), p.size()), status::ok);
    EXPECT_EQ(rec.get_stats().in_flight, 1U);

    // Freeze while reservation is still open.
    ASSERT_TRUE(rec.freeze());
    std::vector<std::uint8_t> out(fr::region_size(512));
    std::size_t n = 0;
    // Must return busy while in_flight > 0.
    EXPECT_EQ(rec.snapshot(clio::mutable_bytes{out.data(), out.size()}, n), status::busy);
    EXPECT_EQ(n, 0U);

    // Committing after freeze fails with disabled and decrements in_flight.
    EXPECT_EQ(rec.commit(r), status::disabled);
    EXPECT_EQ(rec.get_stats().in_flight, 0U);

    // Now snapshot succeeds.
    ASSERT_EQ(rec.snapshot(clio::mutable_bytes{out.data(), out.size()}, n), status::ok);
    EXPECT_EQ(n, fr::region_size(512));
}

TEST(flight_recorder, reserve_crc_computed_from_local_metadata_and_fault_trigger_saturates)
{
    region_buffer region(fr::region_size(512));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);

    // Verify reserve() computes CRC from local (seq, len) rather than re-reading region memory.
    fr::reservation r{};
    ASSERT_EQ(rec.reserve(12, r), status::ok);
    const std::uint32_t nonce = rd32(region.data() + 12);
    std::uint8_t expected_meta[8] = {};
    expected_meta[0] = static_cast<std::uint8_t>(r.sequence);
    expected_meta[4] = 12U;
    EXPECT_EQ(r.crc, ref_crc32(expected_meta, sizeof(expected_meta), nonce));
    rec.abort(r);

    // Verify freeze_from_fault() increments c_triggers and saturates cleanly at UINT32_MAX.
    rec.freeze_from_fault(0x10);
    rec.freeze_from_fault(0x20);
    EXPECT_EQ(rec.get_stats().triggers, 1U);
    // Set c_triggers (offset 228) to 0xFFFFFFFF and call freeze_from_fault again.
    region.data()[228] = 0xFF;
    region.data()[229] = 0xFF;
    region.data()[230] = 0xFF;
    region.data()[231] = 0xFF;
    rec.freeze_from_fault(0x30);
    EXPECT_EQ(rec.get_stats().triggers, 0xFFFFFFFFU);
}

TEST(flight_recorder, overwrite_wrap_waits_for_in_flight_reservations)
{
    // Capacity 120: fits exactly three 40-byte records (24-byte payloads).
    region_buffer region(fr::region_size(120));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);

    // Open reservation 0 at [0, 40) and leave it in flight.
    fr::reservation r0{};
    ASSERT_EQ(rec.reserve(24, r0), status::ok);
    const auto p0 = payload_of(0, 24);
    ASSERT_EQ(rec.write(r0, p0.data(), p0.size()), status::ok);

    // Reservations 1 and 2 fit in the remainder of the current lap ([40, 80) and [80, 120)).
    ASSERT_EQ(rec.append(bv(payload_of(1, 24))), status::ok);
    ASSERT_EQ(rec.append(bv(payload_of(2, 24))), status::ok);

    // Next append would need to wrap to offset 0 while r0 is still in flight: must be rejected
    // with status::busy and counted in dropped, never overwriting r0.
    EXPECT_EQ(rec.append(bv(payload_of(3, 24))), status::busy);
    EXPECT_EQ(rec.get_stats().dropped, 1U);
    EXPECT_EQ(rec.get_stats().in_flight, 1U);

    // Commit r0: in_flight drops to 0.
    ASSERT_EQ(rec.commit(r0), status::ok);
    EXPECT_EQ(rec.get_stats().in_flight, 0U);

    // Now wrapping to offset 0 succeeds and overwrites record 0 cleanly.
    ASSERT_EQ(rec.append(bv(payload_of(4, 24))), status::ok);
    ASSERT_TRUE(rec.freeze());

    const auto d = decode(region.view());
    ASSERT_EQ(d.st, status::ok);
    EXPECT_EQ(d.summary.corrupt, 0U);
    ASSERT_EQ(d.records.size(), 3U);
    EXPECT_EQ(d.records[0].payload, payload_of(1, 24));
    EXPECT_EQ(d.records[1].payload, payload_of(2, 24));
    EXPECT_EQ(d.records[2].payload, payload_of(4, 24));
}
