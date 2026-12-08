// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/log/logger.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace clio;

namespace
{
std::uint64_t fake_now(void* ctx) noexcept
{
    return ++*static_cast<std::uint64_t*>(ctx);
}

struct LoggerTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[2048]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    std::uint64_t ticks = 1000;
    clock_source clk{&fake_now, &ticks,
                     clock_domain{2, clock_kind::monotonic, sync_state::unknown, 32, 1000000, 0}};

    void SetUp() override
    {
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring, &clk), status::ok);
    }

    wire::parsed_record next()
    {
        auto v = ring.peek();
        EXPECT_NE(v.data, nullptr);
        wire::parsed_record p{};
        EXPECT_EQ(wire::parse_record({v.data, v.size}, p), status::ok);
        EXPECT_EQ(p.record_size, v.size);
        std::memcpy(last, v.data, v.size);
        p.args.data = last + (p.args.data - v.data);
        ring.pop();
        return p;
    }
    std::uint8_t last[512]{};
};
} // namespace

TEST_F(LoggerTest, EncodesTypedArguments)
{
    enum class color : std::int16_t
    {
        red = -3
    };
    detail::site s{0xABCD0123, 77, 4, wire::kind::log};
    const char* str = "hello";
    ASSERT_EQ(lg.emit(s, 42U, -5, true, 'x', 1.5f, 2.25, str, color::red, bytes_arg{"\x01\x02", 2}),
              status::ok);
    auto p = next();
    EXPECT_EQ(p.h.event_id, 0xABCD0123U);
    EXPECT_EQ(p.h.module, 77);
    EXPECT_EQ(p.h.lvl, 4);
    EXPECT_EQ(p.h.argc, 9);
    EXPECT_EQ(p.h.sequence, 0U);
    EXPECT_TRUE(p.h.flags & wire::f_timestamp);
    EXPECT_EQ(p.opt.timestamp, 1001U);
    EXPECT_EQ(p.opt.clock_domain, 2);
    wire::reader r(p.args.data, p.args.size);
    wire::arg_value a;
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::uint);
    EXPECT_EQ(a.u, 42U);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::sint);
    EXPECT_EQ(a.s, -5);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::boolean);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::character);
    EXPECT_EQ(a.u, 'x');
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::f32);
    EXPECT_EQ(a.f, 1.5);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::f64);
    EXPECT_EQ(a.f, 2.25);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::str);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(a.b.data), a.b.size), "hello");
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::enumeration);
    EXPECT_EQ(a.s, -3);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::bytes);
    EXPECT_EQ(a.b.size, 2U);
    EXPECT_EQ(r.remaining(), 0U);
}

TEST_F(LoggerTest, LongStringTruncatedAndFlagged)
{
    std::string big(500, 'q');
    detail::site s{1, 1, 2, wire::kind::log};
    EXPECT_EQ(lg.emit(s, big.c_str()), status::truncated);
    auto p = next();
    EXPECT_TRUE(p.h.flags & wire::f_truncated);
    wire::reader r(p.args.data, p.args.size);
    wire::arg_value a;
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.b.size, static_cast<std::size_t>(CLIO_MAX_STRING_ARG));
    EXPECT_EQ(lg.stats().truncated, 1U);
}

TEST_F(LoggerTest, ArgumentsBeyondRecordLimitDropped)
{
    std::string s64(CLIO_MAX_STRING_ARG, 'a');
    detail::site s{1, 1, 2, wire::kind::log};
    const char* p0 = s64.c_str();
    EXPECT_EQ(lg.emit(s, p0, p0, p0, p0, p0, p0, p0, p0), status::truncated);
    auto p = next();
    EXPECT_TRUE(p.h.flags & wire::f_truncated);
    EXPECT_LT(p.h.argc, 8);
    EXPECT_LE(p.record_size, static_cast<std::size_t>(CLIO_MAX_EVENT_SIZE));
}

TEST_F(LoggerTest, SequenceGapRevealsDrops)
{
    detail::site s{1, 1, 2, wire::kind::log};
    std::uint32_t emitted = 0;
    for (int i = 0; i < 200; ++i)
    {
        if (lg.emit(s, static_cast<unsigned>(i)) == status::ok)
        {
            ++emitted;
        }
    }
    EXPECT_EQ(lg.stats().emitted, emitted);
    EXPECT_EQ(lg.stats().dropped, 200U - emitted);
    // Consumed sequence numbers are increasing; the first gap equals the drop count when all
    // drops happen at the end (ring full, never drained).
    std::uint32_t last = 0;
    std::uint32_t n = 0;
    while (!ring.empty())
    {
        auto p = next();
        if (n > 0)
        {
            EXPECT_EQ(p.h.sequence, last + 1);
        }
        last = p.h.sequence;
        ++n;
    }
    EXPECT_EQ(n, emitted);
}

TEST_F(LoggerTest, TextRecords)
{
    EXPECT_EQ(lg.emit_text(9, level::notice, 5, "line"), status::ok);
    auto p = next();
    EXPECT_EQ(p.h.k, wire::kind::text);
    EXPECT_EQ(p.h.argc, 1);
}

TEST(Logger, WithoutRingCountsDrop)
{
    log::logger lg;
    detail::site s{1, 1, 2, wire::kind::log};
    EXPECT_EQ(lg.emit(s, 1), status::detached);
    EXPECT_EQ(lg.stats().dropped, 1U);
}

TEST(Logger, FilterSemantics)
{
    log::filter f;
    f.set_global(level::warning);
    EXPECT_FALSE(f.admits(0, CLIO_LEVEL_INFO));
    EXPECT_TRUE(f.admits(0, CLIO_LEVEL_ERROR));
    ASSERT_EQ(f.set_module(3, level::debug), status::ok);
    EXPECT_TRUE(f.admits(3, CLIO_LEVEL_DEBUG));
    EXPECT_FALSE(f.admits(4, CLIO_LEVEL_DEBUG));
    ASSERT_EQ(f.clear_module(3), status::ok);
    EXPECT_FALSE(f.admits(3, CLIO_LEVEL_DEBUG));
    EXPECT_EQ(f.set_module(CLIO_MAX_MODULES + 1, level::debug), status::invalid_argument);
}

TEST_F(LoggerTest, SessionRecord)
{
    const std::uint8_t id[4] = {1, 2, 3, 4};
    ASSERT_EQ(log::emit_session(lg, {id, 4}, 77, &clk.domain, 1), status::ok);
    auto p = next();
    EXPECT_EQ(p.h.k, wire::kind::session);
    EXPECT_EQ(p.h.argc, 9);
    wire::reader r(p.args.data, p.args.size);
    wire::arg_value a;
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.u, wire::k_format_version);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::bytes);
    EXPECT_EQ(a.b.size, 4U);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.u, 77U);
    for (int i = 0; i < 6; ++i)
    {
        ASSERT_EQ(wire::read_arg(r, a), status::ok);
    }
    EXPECT_EQ(a.u, 0U); // uncertainty_ns of the fixture domain
    EXPECT_EQ(r.remaining(), 0U);
}

TEST_F(LoggerTest, TruncatedStringAndBytesPreserveSubsequentArguments)
{
    std::string big(CLIO_MAX_STRING_ARG + 40, 'z');
    detail::site s{1, 1, 2, wire::kind::log};
    EXPECT_EQ(lg.emit(s, big.c_str(), 42U, "after"), status::truncated);
    auto p = next();
    EXPECT_TRUE(p.h.flags & wire::f_truncated);
    ASSERT_EQ(p.h.argc, 3U);
    wire::reader r(p.args.data, p.args.size);
    wire::arg_value a{};
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::str);
    EXPECT_EQ(a.b.size, static_cast<std::size_t>(CLIO_MAX_STRING_ARG));
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::uint);
    EXPECT_EQ(a.u, 42U);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::str);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(a.b.data), a.b.size), "after");
    EXPECT_EQ(r.remaining(), 0U);

    // Same for truncated bytes_arg followed by another argument.
    std::vector<std::uint8_t> big_bytes(CLIO_MAX_STRING_ARG + 20, 0xAB);
    EXPECT_EQ(lg.emit(s, bytes_arg{big_bytes.data(), big_bytes.size()}, -7), status::truncated);
    p = next();
    EXPECT_TRUE(p.h.flags & wire::f_truncated);
    ASSERT_EQ(p.h.argc, 2U);
    wire::reader rb(p.args.data, p.args.size);
    ASSERT_EQ(wire::read_arg(rb, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::bytes);
    EXPECT_EQ(a.b.size, static_cast<std::size_t>(CLIO_MAX_STRING_ARG));
    ASSERT_EQ(wire::read_arg(rb, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::sint);
    EXPECT_EQ(a.s, -7);
    EXPECT_EQ(rb.remaining(), 0U);
}

TEST_F(LoggerTest, NullPointerSafetyAndEmptyStringView)
{
    detail::site s{1, 1, 2, wire::kind::log};
    const char* null_cstr = nullptr;
    std::string_view empty_sv{};
    ASSERT_EQ(lg.emit(s, empty_sv, null_cstr, bytes_arg{nullptr, 12}), status::ok);
    auto p = next();
    ASSERT_EQ(p.h.argc, 3U);
    wire::reader r(p.args.data, p.args.size);
    wire::arg_value a{};
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::str);
    EXPECT_EQ(a.b.size, 0U); // default-constructed string_view encodes as "", not "(null)"
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::str);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(a.b.data), a.b.size), "(null)");
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::bytes);
    EXPECT_EQ(a.b.size, 0U);
    EXPECT_EQ(r.remaining(), 0U);

    // emit_raw rejects non-zero length with null payload, accepts zero-length null payload.
    wire::header h{};
    h.k = wire::kind::trace;
    h.lvl = CLIO_LEVEL_INFO;
    EXPECT_EQ(lg.emit_raw(h, nullptr, 8, 1), status::invalid_argument);
    EXPECT_EQ(lg.emit_raw(h, nullptr, 0, 0), status::ok);
    (void)next();

    // emit_session rejects non-zero sizes with null pointers, accepts empty/null.
    EXPECT_EQ(log::emit_session(lg, {nullptr, 4}, 1, nullptr, 0), status::invalid_argument);
    EXPECT_EQ(log::emit_session(lg, {nullptr, 0}, 1, nullptr, 1), status::invalid_argument);
    EXPECT_EQ(log::emit_session(lg, {nullptr, 0}, 1, nullptr, 0), status::ok);
    (void)next();
}

TEST_F(LoggerTest, EmitTextTruncatesCleanlyAtBoundaries)
{
    // Long text exceeds CLIO_MAX_EVENT_SIZE and must be truncated cleanly with exact ULEB length.
    std::string long_text(CLIO_MAX_EVENT_SIZE + 500, 'T');
    EXPECT_EQ(lg.emit_text(9, level::info, 1, long_text), status::truncated);
    auto p = next();
    EXPECT_TRUE(p.h.flags & wire::f_truncated);
    EXPECT_LE(p.record_size, static_cast<std::size_t>(CLIO_MAX_EVENT_SIZE));
    wire::reader r(p.args.data, p.args.size);
    wire::arg_value a{};
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::str);
    EXPECT_GT(a.b.size, 0U);
    EXPECT_EQ(r.remaining(), 0U);

    // Default-constructed string_view{} is also safe.
    EXPECT_EQ(lg.emit_text(9, level::info, 2, std::string_view{}), status::ok);
    p = next();
    wire::reader r2(p.args.data, p.args.size);
    ASSERT_EQ(wire::read_arg(r2, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::str);
    EXPECT_EQ(a.b.size, 0U);
    EXPECT_EQ(r2.remaining(), 0U);
}

TEST(Logger, FilterSamplingGlobalAndPerModule)
{
    log::filter f;
    f.set_global(level::info);
    f.set_global_sample(3);

    // Level-filtered records do not advance the sampling counter.
    EXPECT_FALSE(f.admits(0, CLIO_LEVEL_DEBUG));
    EXPECT_FALSE(f.admits(0, CLIO_LEVEL_DEBUG));

    // Out of 9 admitted-level checks, exactly 3 pass (0, 3, 6).
    int passed = 0;
    for (int i = 0; i < 9; ++i)
    {
        if (f.admits(0, CLIO_LEVEL_INFO))
        {
            ++passed;
        }
    }
    EXPECT_EQ(passed, 3);

    // Per-module sampling overrides global sampling.
    ASSERT_EQ(f.set_module_sample(2, 2), status::ok);
    int mod2_passed = 0;
    for (int i = 0; i < 6; ++i)
    {
        if (f.admits(2, CLIO_LEVEL_INFO))
        {
            ++mod2_passed;
        }
    }
    EXPECT_EQ(mod2_passed, 3);

    // Module sample rate of 1 overrides global sampling and admits every record.
    ASSERT_EQ(f.set_module_sample(2, 1), status::ok);
    for (int i = 0; i < 5; ++i)
    {
        EXPECT_TRUE(f.admits(2, CLIO_LEVEL_INFO));
    }

    // Clearing module sample reverts to inheriting global 1-in-3 sampling.
    ASSERT_EQ(f.clear_module_sample(2), status::ok);
    f.set_global_sample(3);
    int inherited_passed = 0;
    for (int i = 0; i < 6; ++i)
    {
        if (f.admits(2, CLIO_LEVEL_INFO))
        {
            ++inherited_passed;
        }
    }
    EXPECT_EQ(inherited_passed, 2);

    EXPECT_EQ(f.set_module_sample(CLIO_MAX_MODULES + 1, 2), status::invalid_argument);
    EXPECT_EQ(f.clear_module_sample(CLIO_MAX_MODULES + 1), status::invalid_argument);
}

TEST_F(LoggerTest, TakeStatsResetsAndReturnsExactDeltas)
{
    detail::site info_site{10, 1, CLIO_LEVEL_INFO, wire::kind::log};
    detail::site err_site{11, 1, CLIO_LEVEL_ERROR, wire::kind::log};
    lg.set_priority_level(level::error);

    // Emit normal, truncated, and overflow records (both low- and high-priority).
    ASSERT_EQ(lg.emit(info_site, 1U), status::ok);
    std::string big(CLIO_MAX_STRING_ARG + 16, 'x');
    ASSERT_EQ(lg.emit(info_site, big.c_str()), status::truncated);

    std::uint64_t expected_emitted = 2;
    std::uint64_t expected_dropped = 0;
    std::uint64_t expected_prio_dropped = 0;
    for (int i = 0; i < 150; ++i)
    {
        if (lg.emit(info_site, static_cast<unsigned>(i)) == status::ok)
        {
            ++expected_emitted;
        }
        else
        {
            ++expected_dropped;
        }
    }
    for (int i = 0; i < 10; ++i)
    {
        if (lg.emit(err_site, static_cast<unsigned>(i)) == status::ok)
        {
            ++expected_emitted;
        }
        else
        {
            ++expected_dropped;
            ++expected_prio_dropped;
        }
    }
    ASSERT_GT(expected_dropped, 0U);
    ASSERT_GT(expected_prio_dropped, 0U);

    const log::logger_stats d1 = lg.take_stats();
    EXPECT_EQ(d1.emitted, expected_emitted);
    EXPECT_EQ(d1.dropped, expected_dropped);
    EXPECT_EQ(d1.truncated, 1U);
    EXPECT_EQ(d1.priority_dropped, expected_prio_dropped);

    // Counters must be zeroed immediately after take_stats().
    const log::logger_stats after = lg.stats();
    EXPECT_EQ(after.emitted, 0U);
    EXPECT_EQ(after.dropped, 0U);
    EXPECT_EQ(after.truncated, 0U);
    EXPECT_EQ(after.priority_dropped, 0U);

    // Drain ring and emit one more batch; second take_stats() returns only the new delta.
    while (!ring.empty())
    {
        ring.pop();
    }
    ASSERT_EQ(lg.emit(err_site, 99U), status::ok);
    const log::logger_stats d2 = lg.take_stats();
    EXPECT_EQ(d2.emitted, 1U);
    EXPECT_EQ(d2.dropped, 0U);
    EXPECT_EQ(d2.truncated, 0U);
    EXPECT_EQ(d2.priority_dropped, 0U);
}

TEST(Logger, TakeStatsConcurrentExactAccounting)
{
    alignas(8) std::uint8_t mem[4096]{};
    buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem, sizeof mem, 1024), status::ok);
    log::logger lg;
    ASSERT_EQ(lg.init(ring), status::ok);
    lg.set_priority_level(level::error);

    constexpr unsigned k_producers = 4;
    constexpr std::uint64_t k_per_producer = 50000;
    std::atomic<bool> producers_done{false};
    std::atomic<std::uint64_t> delivered{0};
    std::atomic<std::uint64_t> total_emitted{0};
    std::atomic<std::uint64_t> total_dropped{0};
    std::atomic<std::uint64_t> total_truncated{0};
    std::atomic<std::uint64_t> total_prio_dropped{0};
    std::atomic<std::uint64_t> expected_prio_dropped{0};

    auto accumulate = [&]() noexcept
    {
        const auto d = lg.take_stats();
        total_emitted.fetch_add(d.emitted, std::memory_order_relaxed);
        total_dropped.fetch_add(d.dropped, std::memory_order_relaxed);
        total_truncated.fetch_add(d.truncated, std::memory_order_relaxed);
        total_prio_dropped.fetch_add(d.priority_dropped, std::memory_order_relaxed);
    };

    std::thread consumer(
        [&]
        {
            std::uint64_t iters = 0;
            while (!producers_done.load(std::memory_order_acquire))
            {
                if (ring.peek().data != nullptr)
                {
                    ring.pop();
                    delivered.fetch_add(1, std::memory_order_relaxed);
                }
                else
                {
                    std::this_thread::yield();
                }
                if ((++iters & 127U) == 0U)
                {
                    accumulate();
                }
            }
            while (ring.peek().data != nullptr)
            {
                ring.pop();
                delivered.fetch_add(1, std::memory_order_relaxed);
            }
        });

    std::vector<std::thread> threads;
    for (unsigned p = 0; p < k_producers; ++p)
    {
        threads.emplace_back(
            [&, p]
            {
                detail::site low_site{100 + p, 1, CLIO_LEVEL_INFO, wire::kind::log};
                detail::site high_site{200 + p, 1, CLIO_LEVEL_ERROR, wire::kind::log};
                std::uint64_t local_prio_drops = 0;
                for (std::uint64_t i = 0; i < k_per_producer; ++i)
                {
                    if ((i & 15U) == 0U)
                    {
                        if (!ok(lg.emit(high_site, p, i)))
                        {
                            ++local_prio_drops;
                        }
                    }
                    else
                    {
                        (void)lg.emit(low_site, p, i);
                    }
                }
                expected_prio_dropped.fetch_add(local_prio_drops, std::memory_order_relaxed);
            });
    }

    for (auto& t : threads)
    {
        t.join();
    }
    producers_done.store(true, std::memory_order_release);
    consumer.join();
    accumulate();

    const std::uint64_t attempted = k_producers * k_per_producer;
    EXPECT_EQ(total_emitted.load() + total_dropped.load(), attempted);
    EXPECT_EQ(delivered.load(), total_emitted.load());
    EXPECT_EQ(total_truncated.load(), 0U);
    EXPECT_EQ(total_prio_dropped.load(), expected_prio_dropped.load());
    // Final counters must be zero.
    const auto rem = lg.stats();
    EXPECT_EQ(rem.emitted, 0U);
    EXPECT_EQ(rem.dropped, 0U);
    EXPECT_EQ(rem.truncated, 0U);
    EXPECT_EQ(rem.priority_dropped, 0U);
}
