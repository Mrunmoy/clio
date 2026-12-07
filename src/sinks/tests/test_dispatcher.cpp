// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/log/logger.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/stream_sink.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <thread>
#include <vector>

using namespace clio;
using namespace clio::sinks;

namespace
{
struct recorded
{
    wire::kind k;
    std::uint8_t lvl;
    std::uint32_t seq;
    std::vector<std::uint8_t> raw;
};

// Copies every record it receives (the views die after consume()).
class recording_sink final : public sink
{
public:
    status consume(const wire::parsed_record& rec, bytes_view raw) noexcept override
    {
        records.push_back({rec.h.k, rec.h.lvl, rec.h.sequence,
                           std::vector<std::uint8_t>(raw.data, raw.data + rec.record_size)});
        return reply;
    }
    std::vector<recorded> records;
    status reply = status::ok;
};

std::map<std::uint64_t, std::uint64_t> loss_pairs(const recorded& r)
{
    wire::parsed_record p{};
    EXPECT_EQ(wire::parse_record({r.raw.data(), r.raw.size()}, p), status::ok);
    wire::reader rd(p.args.data, p.args.size);
    std::map<std::uint64_t, std::uint64_t> m;
    for (unsigned i = 0; i + 1 < p.h.argc; i += 2)
    {
        wire::arg_value id{};
        wire::arg_value v{};
        EXPECT_EQ(wire::read_arg(rd, id), status::ok);
        EXPECT_EQ(wire::read_arg(rd, v), status::ok);
        m[id.u] = v.u;
    }
    return m;
}

struct DispatcherTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[4096]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    dispatcher d;
    detail::site site{0x1234, 7, static_cast<std::uint8_t>(level::info), wire::kind::log};

    void SetUp() override
    {
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring), status::ok);
    }
    void init(dispatcher_config cfg = {})
    {
        ASSERT_EQ(d.init(ring, cfg), status::ok);
    }
    void emit(unsigned n, level l = level::info)
    {
        detail::site s = site;
        s.lvl = static_cast<std::uint8_t>(l);
        for (unsigned i = 0; i < n; ++i)
        {
            ASSERT_EQ(lg.emit(s, i), status::ok);
        }
    }
};
} // namespace

TEST_F(DispatcherTest, EveryRecordOfferedOnceToEverySinkThenPopped)
{
    dispatcher_config cfg;
    cfg.emit_loss_records = false;
    init(cfg);
    recording_sink a;
    recording_sink b;
    null_sink n;
    ASSERT_EQ(d.attach(a), status::ok);
    ASSERT_EQ(d.attach(b), status::ok);
    ASSERT_EQ(d.attach(n), status::ok);
    emit(20);
    EXPECT_EQ(d.drain(7), 7U);
    EXPECT_EQ(d.drain(100), 13U);
    EXPECT_TRUE(ring.empty());
    ASSERT_EQ(a.records.size(), 20U);
    ASSERT_EQ(b.records.size(), 20U);
    for (std::uint32_t i = 0; i < 20; ++i)
    {
        EXPECT_EQ(a.records[i].seq, i);
        EXPECT_EQ(b.records[i].raw, a.records[i].raw);
    }
    EXPECT_EQ(n.stats().accepted, 20U);
    const auto st = d.stats();
    EXPECT_EQ(st.drained, 20U);
    EXPECT_EQ(st.delivered, 20U);
    EXPECT_EQ(st.undelivered, 0U);
}

TEST_F(DispatcherTest, LevelAndKindFiltersAreCountedAsFilteredNotLost)
{
    dispatcher_config cfg;
    cfg.emit_loss_records = false;
    init(cfg);
    recording_sink warn_only;
    warn_only.set_min_level(level::warning);
    recording_sink no_log;
    no_log.set_kind_mask(k_all_kinds & ~kind_bit(wire::kind::log));
    ASSERT_EQ(d.attach(warn_only), status::ok);
    ASSERT_EQ(d.attach(no_log), status::ok);
    emit(3, level::info);
    emit(2, level::error);
    ASSERT_EQ(lg.emit_text(9, level::debug, 0, "hello"), status::ok);
    d.drain(100);
    EXPECT_EQ(warn_only.records.size(), 2U);
    EXPECT_EQ(warn_only.stats().filtered, 4U);
    ASSERT_EQ(no_log.records.size(), 1U);
    EXPECT_EQ(no_log.records[0].k, wire::kind::text);
    EXPECT_EQ(no_log.stats().filtered, 5U);
    EXPECT_EQ(warn_only.stats().dropped + no_log.stats().dropped, 0U);
    EXPECT_EQ(d.loss()[loss_counter::sink_dropped], 0U);
}

TEST_F(DispatcherTest, NoSinkStillPopsAndCountsUndelivered)
{
    init();
    emit(5);
    EXPECT_EQ(d.drain(100), 5U);
    EXPECT_TRUE(ring.empty());
    auto st = d.stats();
    EXPECT_EQ(st.undelivered, 5U);
    EXPECT_EQ(st.delivered, 0U);
    EXPECT_EQ(st.loss_records, 0U); // nobody to send it to
    EXPECT_EQ(d.loss()[loss_counter::sink_dropped], 5U);

    // The first sink attached afterwards learns about the loss.
    recording_sink s;
    ASSERT_EQ(d.attach(s), status::ok);
    d.drain(100);
    ASSERT_EQ(s.records.size(), 1U);
    EXPECT_EQ(s.records[0].k, wire::kind::loss);
    auto m = loss_pairs(s.records[0]);
    EXPECT_EQ(m[5], 5U);
    EXPECT_EQ(d.stats().loss_records, 1U);
    // No change, no new loss record.
    d.drain(100);
    EXPECT_EQ(s.records.size(), 1U);
}

TEST_F(DispatcherTest, LossRecordReportsRingDropsAndSinkDrops)
{
    std::uint64_t seq_calls = 0;
    dispatcher_config cfg;
    cfg.next_sequence = [](void* c) noexcept -> std::uint32_t
    { return static_cast<std::uint32_t>(++*static_cast<std::uint64_t*>(c) + 1000); };
    cfg.sequence_ctx = &seq_calls;
    cfg.collect_loss = [](void* c, loss_snapshot& s) noexcept
    { s[loss_counter::logger_dropped] = static_cast<log::logger*>(c)->stats().dropped; };
    cfg.collect_ctx = &lg;
    init(cfg);
    recording_sink good;
    recording_sink full;
    full.reply = status::no_space;
    full.set_kind_mask(kind_bit(wire::kind::log));
    ASSERT_EQ(d.attach(good), status::ok);
    ASSERT_EQ(d.attach(full), status::ok);

    // Overfill the ring.
    unsigned ok = 0;
    for (unsigned i = 0; i < 1000; ++i)
    {
        if (lg.emit(site, i) == status::ok)
        {
            ++ok;
        }
    }
    const auto rs = ring.stats();
    ASSERT_GT(rs.dropped_no_space, 0U);
    EXPECT_EQ(d.drain(10000), ok);
    ASSERT_EQ(good.records.size(), ok + 1U);
    const recorded& loss = good.records.back();
    EXPECT_EQ(loss.k, wire::kind::loss);
    EXPECT_EQ(loss.seq, 1001U);
    auto m = loss_pairs(loss);
    EXPECT_EQ(m[1], rs.dropped_no_space);
    EXPECT_EQ(m[3], lg.stats().dropped);
    EXPECT_EQ(m[5], ok);
    EXPECT_EQ(m.count(6), 0U);
    EXPECT_EQ(full.stats().dropped, ok);
}

TEST_F(DispatcherTest, LossIntervalCountsDrainsWithoutClock)
{
    dispatcher_config cfg;
    cfg.loss_interval = 3;
    init(cfg);
    recording_sink s;
    recording_sink dropper;
    dropper.reply = status::no_space;
    dropper.set_kind_mask(kind_bit(wire::kind::log));
    ASSERT_EQ(d.attach(s), status::ok);
    ASSERT_EQ(d.attach(dropper), status::ok);
    unsigned losses = 0;
    for (int i = 0; i < 9; ++i)
    {
        emit(1);
        d.drain(10);
    }
    for (auto& r : s.records)
    {
        losses += r.k == wire::kind::loss ? 1U : 0U;
    }
    // First change reported at once, then at most every third drain.
    EXPECT_EQ(losses, 3U);
}

TEST_F(DispatcherTest, LossIntervalUsesClockTicks)
{
    std::uint64_t now = 100;
    clock_source clk{[](void* c) noexcept { return *static_cast<std::uint64_t*>(c); }, &now,
                     clock_domain{1, clock_kind::monotonic, sync_state::unknown, 64, 1000, 0}};
    dispatcher_config cfg;
    cfg.clock = &clk;
    cfg.loss_interval = 50;
    init(cfg);
    recording_sink s;
    recording_sink dropper;
    dropper.reply = status::no_space;
    dropper.set_kind_mask(kind_bit(wire::kind::log));
    ASSERT_EQ(d.attach(s), status::ok);
    ASSERT_EQ(d.attach(dropper), status::ok);
    std::vector<std::uint64_t> stamps;
    for (int i = 0; i < 20; ++i)
    {
        emit(1);
        d.drain(10);
        now += 10;
    }
    for (auto& r : s.records)
    {
        if (r.k == wire::kind::loss)
        {
            wire::parsed_record p{};
            ASSERT_EQ(wire::parse_record({r.raw.data(), r.raw.size()}, p), status::ok);
            ASSERT_TRUE(p.h.flags & wire::f_timestamp);
            stamps.push_back(p.opt.timestamp);
        }
    }
    ASSERT_EQ(stamps.size(), 4U);
    for (std::size_t i = 1; i < stamps.size(); ++i)
    {
        EXPECT_GE(stamps[i] - stamps[i - 1], 50U);
    }
}

TEST_F(DispatcherTest, CorruptRecordIsPoppedAndCounted)
{
    dispatcher_config cfg;
    cfg.emit_loss_records = false;
    init(cfg);
    recording_sink s;
    ASSERT_EQ(d.attach(s), status::ok);
    const std::uint8_t junk[20] = {0xEE};
    ASSERT_EQ(ring.write(junk, sizeof junk), status::ok);
    emit(1);
    EXPECT_EQ(d.drain(10), 2U);
    EXPECT_EQ(d.stats().corrupt, 1U);
    EXPECT_EQ(s.records.size(), 1U);
}

TEST_F(DispatcherTest, AttachDetachTableRules)
{
    init();
    std::vector<null_sink> sinks(CLIO_MAX_SINKS + 1);
    for (std::size_t i = 0; i < CLIO_MAX_SINKS; ++i)
    {
        ASSERT_EQ(d.attach(sinks[i]), status::ok);
    }
    EXPECT_EQ(d.attach(sinks[CLIO_MAX_SINKS]), status::no_space);
    EXPECT_EQ(d.attach(sinks[0]), status::invalid_argument);
    EXPECT_EQ(d.detach(sinks[CLIO_MAX_SINKS]), status::detached);
    EXPECT_EQ(d.detach(sinks[1]), status::ok);
    EXPECT_EQ(d.detach(sinks[1]), status::detached);
    EXPECT_FALSE(d.attached(sinks[1]));
    EXPECT_EQ(d.attach(sinks[CLIO_MAX_SINKS]), status::ok);
}

namespace
{
class self_detaching_sink final : public sink
{
public:
    status consume(const wire::parsed_record&, bytes_view) noexcept override
    {
        result = owner->detach(*this);
        return status::ok;
    }
    dispatcher* owner = nullptr;
    status result = status::ok;
};
} // namespace

TEST_F(DispatcherTest, DetachFromInsideCallbackReportsBusy)
{
    init();
    self_detaching_sink s;
    s.owner = &d;
    ASSERT_EQ(d.attach(s), status::ok);
    emit(1);
    d.drain(1);
    EXPECT_EQ(s.result, status::busy);
    EXPECT_TRUE(d.attached(s));
    EXPECT_EQ(d.detach(s), status::ok);
}

TEST_F(DispatcherTest, SlowTransportDoesNotBlockOtherSinksOrProducer)
{
    dispatcher_config cfg;
    cfg.emit_loss_records = false;
    init(cfg);
    // Transport that never accepts a byte.
    transport stuck{[](void*, const std::uint8_t*, std::size_t) noexcept -> std::size_t
                    { return 0; }, nullptr, nullptr};
    std::uint8_t staging[300];
    stream_sink slow;
    ASSERT_EQ(slow.init(stuck, staging, sizeof staging), status::ok);
    recording_sink fast;
    ASSERT_EQ(d.attach(slow), status::ok);
    ASSERT_EQ(d.attach(fast), status::ok);
    for (int round = 0; round < 10; ++round)
    {
        emit(30);
        d.drain(1000);
        EXPECT_TRUE(ring.empty());
    }
    EXPECT_EQ(fast.records.size(), 300U);
    const auto ss = slow.stats();
    EXPECT_EQ(ss.accepted + ss.dropped, 300U);
    EXPECT_GT(ss.dropped, 250U);
    EXPECT_EQ(lg.stats().dropped, 0U);
    // The stuck transport was tried once, then left alone until it notifies.
    EXPECT_EQ(slow.stream_statistics().write_calls, 1U);
    EXPECT_EQ(d.loss()[loss_counter::sink_dropped], ss.dropped);
}

namespace
{
// Sink whose callbacks are checked against its lifetime: after a successful detach, any call is
// a violation.
class guarded_sink final : public sink
{
public:
    status consume(const wire::parsed_record&, bytes_view) noexcept override
    {
        if (!live.load(std::memory_order_acquire))
        {
            violations.fetch_add(1);
        }
        inside.fetch_add(1);
        for (int i = 0; i < 200; ++i)
        {
            spin.fetch_add(1, std::memory_order_relaxed);
        }
        calls.fetch_add(1);
        if (!live.load(std::memory_order_acquire))
        {
            violations.fetch_add(1);
        }
        inside.fetch_sub(1);
        return status::ok;
    }
    std::atomic<bool> live{false};
    std::atomic<int> spin{0};
    std::atomic<int> inside{0};
    std::atomic<std::uint64_t> calls{0};
    std::atomic<std::uint64_t> violations{0};
};
} // namespace

TEST_F(DispatcherTest, DetachRaceNeverCallsDetachedSink)
{
    dispatcher_config cfg;
    cfg.emit_loss_records = false;
    init(cfg);
    guarded_sink g[2];
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> busy_seen{0};

    std::thread producer(
        [&]
        {
            unsigned i = 0;
            while (!stop.load())
            {
                (void)lg.emit(site, i++);
            }
        });
    std::thread consumer(
        [&]
        {
            while (!stop.load())
            {
                d.drain(64);
            }
        });
    std::thread churn(
        [&]
        {
            // At least 4000 attach/detach cycles, and keep going (bounded) until the dispatcher
            // has delivered to a sink at least once: on a loaded machine the producer and
            // consumer threads may not have run at all during the first 4000 cycles.
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            for (int iter = 0;
                 iter < 4000 || (g[0].calls.load() + g[1].calls.load() == 0U &&
                                 std::chrono::steady_clock::now() < deadline);
                 ++iter)
            {
                guarded_sink& s = g[iter % 2];
                s.live.store(true, std::memory_order_release);
                ASSERT_EQ(d.attach(s), status::ok);
                std::this_thread::yield();
                for (;;)
                {
                    const status st = d.detach(s);
                    if (st == status::ok)
                    {
                        break;
                    }
                    ASSERT_EQ(st, status::busy);
                    busy_seen.fetch_add(1);
                }
                // After ok, the dispatcher must not be inside nor enter the sink again.
                EXPECT_EQ(s.inside.load(), 0);
                s.live.store(false, std::memory_order_release);
            }
        });
    churn.join();
    stop.store(true);
    producer.join();
    consumer.join();
    EXPECT_EQ(g[0].violations.load() + g[1].violations.load(), 0U);
    EXPECT_GT(g[0].calls.load() + g[1].calls.load(), 0U);
    RecordProperty("busy_retries", std::to_string(busy_seen.load()));
}
