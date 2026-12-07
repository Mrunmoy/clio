// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Test configuration (tests/CMakeLists.txt): module storage traced, module network TRACE OFF.

#define CLIO_MODULE_NAME storage
#include "clio/trace.hpp"
#include "trace_test_util.hpp"

#include <gtest/gtest.h>

using namespace clio;
using clio_test::decoded;

namespace
{
int g_evaluations = 0;
int side_effect()
{
    return ++g_evaluations;
}

std::uint64_t g_clock_reads = 0;
std::uint64_t counting_clock(void*) noexcept
{
    return ++g_clock_reads;
}

std::uint32_t g_ctx_id = 0;
bool g_in_isr = false;
std::uint16_t g_irq = 0;
std::uint32_t ctx_id(void*) noexcept
{
    return g_ctx_id;
}
bool in_isr(void*) noexcept
{
    return g_in_isr;
}
std::uint16_t irq_id(void*) noexcept
{
    return g_irq;
}

struct TraceTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[1U << 16]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    clock_source clk{&counting_clock, nullptr, {}};
    context_source cs{&ctx_id, nullptr, &in_isr, &irq_id, nullptr};

    void SetUp() override
    {
        trace::reset();
        g_evaluations = 0;
        g_clock_reads = 0;
        g_ctx_id = 0;
        g_in_isr = false;
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring, &clk), status::ok);
        trace::install(&lg);
    }
    void TearDown() override
    {
        trace::reset();
    }
};

std::uint32_t op_of(const decoded& d)
{
    return static_cast<std::uint32_t>(d.u(0));
}
} // namespace

TEST_F(TraceTest, ScopeEmitsBeginAndEndWithDictionaryEntries)
{
    {
        CLIO_TRACE_SCOPE("parse_frame");
        EXPECT_NE(trace::current_span(), 0U);
    }
    EXPECT_EQ(trace::current_span(), 0U);
    auto r = clio_test::drain(ring);
    ASSERT_EQ(r.size(), 2U);
    EXPECT_EQ(r[0].h.k, wire::kind::trace);
    EXPECT_EQ(r[0].h.lvl, trace::k_trace_level);
    EXPECT_EQ(r[0].h.module, module_id("storage"));
    EXPECT_EQ(op_of(r[0]), 1U);
    EXPECT_EQ(r[0].args.size(), 3U);
    EXPECT_EQ(r[0].u(2), 0U); // root span
    EXPECT_EQ(op_of(r[1]), 2U);
    EXPECT_EQ(r[1].args.size(), 2U);
    EXPECT_EQ(r[1].u(1), r[0].u(1));

    clio_test::dict_entry b;
    clio_test::dict_entry e;
    ASSERT_TRUE(clio_test::find_dict(r[0].h.event_id, b));
    ASSERT_TRUE(clio_test::find_dict(r[1].h.event_id, e));
    EXPECT_EQ(b.kind, 4);
    EXPECT_EQ(b.text, "parse_frame");
    EXPECT_EQ(b.signature, "uuu");
    EXPECT_EQ(e.signature, "uu");
    EXPECT_EQ(r[0].h.event_id, clio_test::expected_event_id(4, 0, "storage", "parse_frame", "uuu"));
    EXPECT_EQ(r[1].h.event_id, clio_test::expected_event_id(4, 0, "storage", "parse_frame", "uu"));
}

TEST_F(TraceTest, NestedScopesRecordParent)
{
    {
        CLIO_TRACE_SCOPE("outer");
        {
            CLIO_TRACE_SCOPE("inner");
            CLIO_TRACE_SCOPE("inner2"); // two scopes in one block
            EXPECT_EQ(trace::open_depth(), 3U);
        }
    }
    auto r = clio_test::drain(ring);
    ASSERT_EQ(r.size(), 6U);
    const auto outer = r[0].u(1);
    const auto inner = r[1].u(1);
    EXPECT_EQ(r[1].u(2), outer);
    EXPECT_EQ(r[2].u(2), inner);
    EXPECT_EQ(r[3].u(1), r[2].u(1)); // inner2 ends first
    EXPECT_EQ(r[4].u(1), inner);
    EXPECT_EQ(r[5].u(1), outer);
}

TEST_F(TraceTest, RuntimeDisabledReadsNoClockAndEvaluatesNothing)
{
    trace::set_enabled(false);
    {
        CLIO_TRACE_SCOPE("s");
        CLIO_TRACE_INSTANT("i", side_effect());
        CLIO_TRACE_COUNTER("c", side_effect());
        CLIO_TRACE_ASYNC_BEGIN("a", side_effect());
        CLIO_TRACE_BEGIN("b");
        CLIO_TRACE_END("b");
    }
    EXPECT_EQ(g_evaluations, 0);
    EXPECT_EQ(g_clock_reads, 0U);
    EXPECT_TRUE(clio_test::drain(ring).empty());
    trace::set_enabled(true);
    CLIO_TRACE_INSTANT("i", side_effect());
    EXPECT_EQ(g_evaluations, 1);
    EXPECT_EQ(g_clock_reads, 1U);
}

TEST_F(TraceTest, ScopeBegunWhileEnabledEndsAfterDisable)
{
    {
        CLIO_TRACE_SCOPE("s");
        trace::set_enabled(false);
    }
    auto r = clio_test::drain(ring);
    ASSERT_EQ(r.size(), 2U);
    EXPECT_EQ(op_of(r[1]), 2U);
}

TEST_F(TraceTest, CompiledOutModuleEvaluatesNothing)
{
    CLIO_TRACE_INSTANT_M(network, "x", side_effect());
    CLIO_TRACE_COUNTER_M(network, "x", side_effect());
    CLIO_TRACE_ASYNC_END_M(network, "x", side_effect());
    {
        CLIO_TRACE_SCOPE_M(network, "x");
        CLIO_TRACE_BEGIN_M(network, "y");
        CLIO_TRACE_END_M(network, "y");
    }
    EXPECT_EQ(g_evaluations, 0);
    EXPECT_EQ(g_clock_reads, 0U);
    EXPECT_TRUE(clio_test::drain(ring).empty());
    static_assert(!CLIO_TRACE_ENABLED(network));
    static_assert(CLIO_TRACE_ENABLED(storage));
    static_assert(CLIO_TRACE_ENABLED(some_unregistered_module)); // CLIO_DEFAULT_TRACE=1
}

TEST_F(TraceTest, InstantCounterAsync)
{
    const std::uint16_t len = 12;
    CLIO_TRACE_INSTANT("header", len, -3, "ok");
    CLIO_TRACE_INSTANT("bare");
    CLIO_TRACE_COUNTER("depth", -42);
    const auto corr = trace::next_correlation_id();
    CLIO_TRACE_ASYNC_BEGIN("xfer", corr);
    CLIO_TRACE_ASYNC_END("xfer", corr);
    auto r = clio_test::drain(ring);
    ASSERT_EQ(r.size(), 5U);
    EXPECT_EQ(op_of(r[0]), 3U);
    ASSERT_EQ(r[0].args.size(), 4U);
    EXPECT_EQ(r[0].u(1), 12U);
    EXPECT_EQ(r[0].args[2].s, -3);
    EXPECT_EQ(r[0].args[3].b, "ok");
    clio_test::dict_entry d;
    ASSERT_TRUE(clio_test::find_dict(r[0].h.event_id, d));
    EXPECT_EQ(d.signature, "uuis");
    EXPECT_EQ(d.fields, "op,len, -3, \"ok\"");
    EXPECT_EQ(r[1].args.size(), 1U);
    ASSERT_TRUE(clio_test::find_dict(r[1].h.event_id, d));
    EXPECT_EQ(d.signature, "u");
    EXPECT_EQ(op_of(r[2]), 4U);
    EXPECT_EQ(r[2].args[1].t, wire::tag::sint);
    EXPECT_EQ(r[2].args[1].s, -42);
    EXPECT_EQ(op_of(r[3]), 5U);
    EXPECT_EQ(op_of(r[4]), 6U);
    EXPECT_EQ(r[3].u(1), corr);
    EXPECT_EQ(r[4].u(1), corr);
}

TEST_F(TraceTest, ManualBeginEndPairsByName)
{
    CLIO_TRACE_BEGIN("flush");
    CLIO_TRACE_BEGIN("write");
    CLIO_TRACE_END("flush"); // wrong order: top is "write"; ignored and counted
    EXPECT_EQ(trace::stats().unmatched_end, 1U);
    CLIO_TRACE_END("write");
    CLIO_TRACE_END("flush");
    CLIO_TRACE_END("flush"); // nothing open
    EXPECT_EQ(trace::stats().unmatched_end, 2U);
    auto r = clio_test::drain(ring);
    ASSERT_EQ(r.size(), 4U);
    EXPECT_EQ(r[1].u(2), r[0].u(1));
    EXPECT_EQ(r[2].u(1), r[1].u(1));
    EXPECT_EQ(r[3].u(1), r[0].u(1));
    EXPECT_EQ(trace::open_depth(), 0U);
}

TEST_F(TraceTest, ScopeClosesLeakedManualBegins)
{
    {
        CLIO_TRACE_SCOPE("outer");
        CLIO_TRACE_BEGIN("leaked");
    }
    EXPECT_EQ(trace::open_depth(), 0U);
    EXPECT_EQ(trace::stats().unmatched_end, 1U);
}

TEST_F(TraceTest, ScopeUnwindResetsOverflowAndAccountsUnmatched)
{
    {
        CLIO_TRACE_SCOPE("outer");
        for (int i = 0; i < CLIO_TRACE_MAX_DEPTH + 2; ++i)
        {
            CLIO_TRACE_BEGIN("leaked");
        }
        EXPECT_EQ(trace::stats().depth_overflow, 3U);
    }
    EXPECT_EQ(trace::open_depth(), 0U);
    EXPECT_EQ(trace::stats().unmatched_end, static_cast<std::uint32_t>(CLIO_TRACE_MAX_DEPTH + 2));
    // Subsequent spans must not be wedged in overflow state.
    {
        CLIO_TRACE_SCOPE("fresh");
        EXPECT_EQ(trace::open_depth(), 1U);
    }
    EXPECT_EQ(trace::open_depth(), 0U);
    EXPECT_EQ(trace::stats().depth_overflow, 3U);
}

TEST_F(TraceTest, DepthOverflowStartsNoSpanAndStaysBalanced)
{
    struct rec
    {
        static void go(int n)
        {
            CLIO_TRACE_SCOPE("rec");
            if (n > 0)
            {
                go(n - 1);
            }
        }
    };
    rec::go(CLIO_TRACE_MAX_DEPTH + 3); // MAX_DEPTH + 4 activations
    EXPECT_EQ(trace::stats().depth_overflow, 4U);
    EXPECT_EQ(trace::stats().unmatched_end, 0U);
    EXPECT_EQ(trace::open_depth(), 0U);
    auto r = clio_test::drain(ring);
    EXPECT_EQ(r.size(), 2U * CLIO_TRACE_MAX_DEPTH);
    // After the overflow, a new span is a root again.
    {
        CLIO_TRACE_SCOPE("after");
    }
    r = clio_test::drain(ring);
    ASSERT_EQ(r.size(), 2U);
    EXPECT_EQ(r[0].u(2), 0U);
}

TEST_F(TraceTest, ContextsTrackedSeparately)
{
    trace::set_context_source(&cs);
    g_ctx_id = 1;
    CLIO_TRACE_BEGIN("a");
    const auto a = trace::current_span();
    g_ctx_id = 2;
    EXPECT_EQ(trace::current_span(), 0U);
    CLIO_TRACE_BEGIN("b");
    const auto b = trace::current_span();
    // An interrupt preempting context 2 gets its own stack: root span.
    g_in_isr = true;
    g_irq = 7;
    {
        CLIO_TRACE_SCOPE("isr");
        EXPECT_NE(trace::current_span(), b);
    }
    g_in_isr = false;
    g_ctx_id = 1;
    CLIO_TRACE_END("a");
    g_ctx_id = 2;
    CLIO_TRACE_END("b");
    auto r = clio_test::drain(ring);
    ASSERT_EQ(r.size(), 6U);
    EXPECT_EQ(r[0].u(1), a);
    EXPECT_EQ(r[1].u(1), b);
    EXPECT_EQ(r[1].u(2), 0U); // b is not a child of a
    EXPECT_EQ(r[2].u(2), 0U); // ISR span is not a child of b
    EXPECT_EQ(r[4].u(1), a);
    EXPECT_EQ(r[5].u(1), b);
}

TEST_F(TraceTest, ContextTableOverflowCounted)
{
    trace::set_context_source(&cs);
    for (std::uint32_t i = 0; i < CLIO_MAX_TRACE_CONTEXTS; ++i)
    {
        g_ctx_id = 100 + i;
        CLIO_TRACE_BEGIN("hold");
    }
    g_ctx_id = 999;
    {
        CLIO_TRACE_SCOPE("nope");
        EXPECT_EQ(trace::current_span(), 0U);
    }
    EXPECT_EQ(trace::stats().context_overflow, 1U);
    EXPECT_EQ(trace::stats().unmatched_end, 0U);
    for (std::uint32_t i = 0; i < CLIO_MAX_TRACE_CONTEXTS; ++i)
    {
        g_ctx_id = 100 + i;
        CLIO_TRACE_END("hold");
    }
    // Slots are released when their stacks empty.
    g_ctx_id = 999;
    {
        CLIO_TRACE_SCOPE("yes");
        EXPECT_NE(trace::current_span(), 0U);
    }
    EXPECT_EQ(trace::stats().context_overflow, 1U);
}

TEST_F(TraceTest, NoLoggerCountsAndFallsBackToLogInstalled)
{
    trace::install(nullptr);
    log::install(nullptr);
    CLIO_TRACE_INSTANT("x");
    EXPECT_EQ(trace::stats().no_logger, 1U);
    log::install(&lg);
    CLIO_TRACE_INSTANT("x");
    log::install(nullptr);
    EXPECT_EQ(clio_test::drain(ring).size(), 1U);
}

TEST_F(TraceTest, RingFullCountsEmitFailure)
{
    alignas(8) static std::uint8_t small[64];
    buffer::mpsc_ring tiny;
    ASSERT_EQ(tiny.init(small, sizeof small), status::ok);
    log::logger l2;
    ASSERT_EQ(l2.init(tiny), status::ok);
    trace::install(&l2);
    for (int i = 0; i < 10; ++i)
    {
        CLIO_TRACE_COUNTER("c", i);
    }
    EXPECT_GT(trace::stats().emit_failed, 0U);
}

TEST(TraceIds, SpanIdsSkipZeroOnWrap)
{
    trace::reset();
    std::uint32_t last = 0;
    for (int i = 0; i < 100; ++i)
    {
        const auto id = trace::next_span_id();
        EXPECT_NE(id, 0U);
        EXPECT_GT(id, last);
        last = id;
    }
    trace::reset();
}

namespace
{
std::uint32_t g_cs_enters = 0;
std::uint32_t cs_enter(void*) noexcept
{
    ++g_cs_enters;
    return 0xAB;
}
void cs_exit(void*, std::uint32_t s) noexcept
{
    EXPECT_EQ(s, 0xABU);
}
} // namespace

TEST(TraceIds, IdLockAcceptedOnCasTargets)
{
    trace::reset();
    critical_section lock{&cs_enter, &cs_exit, nullptr};
    trace::set_id_lock(&lock);
    EXPECT_NE(trace::next_span_id(), 0U);
    trace::reset();
}
