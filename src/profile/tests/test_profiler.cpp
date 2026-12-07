// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/profile/profiler.hpp"

#include <gtest/gtest.h>

using namespace clio;
using namespace clio::profile;

namespace
{
struct ProfilerTest : ::testing::Test
{
    scope_entry table[8];
    frame stack[4];
    profiler p;
    void SetUp() override
    {
        ASSERT_EQ(p.init(table, 8, stack, 4), status::ok);
    }
    scope_entry get(std::uint32_t id)
    {
        scope_entry e;
        EXPECT_EQ(p.find(id, e), status::ok) << id;
        return e;
    }
};

std::uint64_t g_now = 0;
std::uint64_t fake_clock(void*) noexcept
{
    return g_now;
}
} // namespace

TEST_F(ProfilerTest, InclusiveExclusiveNested)
{
    ASSERT_EQ(p.enter_at(1, 0, "a"), status::ok);
    ASSERT_EQ(p.enter_at(2, 10, "b"), status::ok);
    ASSERT_EQ(p.exit_at(30), status::ok);
    ASSERT_EQ(p.enter_at(2, 35), status::ok);
    ASSERT_EQ(p.exit_at(40), status::ok);
    ASSERT_EQ(p.exit_at(50), status::ok);
    const auto a = get(1);
    const auto b = get(2);
    EXPECT_STREQ(a.name, "a");
    EXPECT_EQ(a.calls, 1U);
    EXPECT_EQ(a.inclusive, 50U);
    EXPECT_EQ(a.exclusive, 25U);
    EXPECT_EQ(b.calls, 2U);
    EXPECT_EQ(b.inclusive, 25U);
    EXPECT_EQ(b.exclusive, 25U);
    EXPECT_EQ(b.max_inclusive, 20U);
    EXPECT_EQ(p.depth(), 0U);
}

TEST_F(ProfilerTest, RecursionCountsInclusiveOnce)
{
    ASSERT_EQ(p.enter_at(7, 0), status::ok);
    ASSERT_EQ(p.enter_at(7, 10), status::ok);
    ASSERT_EQ(p.enter_at(7, 12), status::ok);
    ASSERT_EQ(p.exit_at(15), status::ok);
    ASSERT_EQ(p.exit_at(20), status::ok);
    ASSERT_EQ(p.exit_at(40), status::ok);
    const auto e = get(7);
    EXPECT_EQ(e.calls, 3U);
    EXPECT_EQ(e.inclusive, 40U);
    EXPECT_EQ(e.exclusive, 40U);
    EXPECT_EQ(e.max_inclusive, 40U);
    EXPECT_EQ(e.active, 0U);
}

TEST_F(ProfilerTest, InterruptTimeIsSubtractedWithNesting)
{
    ASSERT_EQ(p.enter_at(1, 0), status::ok);
    ASSERT_EQ(p.enter_at(2, 5), status::ok);
    p.exclude_begin_at(10);
    p.exclude_begin_at(12); // nested interrupt
    p.exclude_end_at(20);
    p.exclude_end_at(25);
    EXPECT_EQ(p.excluded_total(), 15U);
    ASSERT_EQ(p.exit_at(30), status::ok); // b: 25 wall - 15 excluded
    p.exclude_begin_at(40);
    p.exclude_end_at(44);
    ASSERT_EQ(p.exit_at(50), status::ok); // a: 50 wall - 19 excluded
    EXPECT_EQ(get(2).inclusive, 10U);
    EXPECT_EQ(get(1).inclusive, 31U);
    EXPECT_EQ(get(1).exclusive, 21U);
    p.exclude_end_at(60);
    EXPECT_EQ(p.stats().exclusion_unbalanced, 1U);
}

TEST_F(ProfilerTest, StackOverflowKeepsBalanceAndAttributesToParent)
{
    for (std::uint32_t i = 1; i <= 4; ++i)
    {
        ASSERT_EQ(p.enter_at(i, i), status::ok);
    }
    EXPECT_EQ(p.enter_at(5, 10), status::no_space);
    EXPECT_EQ(p.enter_at(6, 11), status::no_space);
    EXPECT_EQ(p.depth(), 6U);
    EXPECT_EQ(p.exit_at(20), status::ok);
    EXPECT_EQ(p.exit_at(30), status::ok);
    EXPECT_EQ(p.exit_at(40), status::ok); // scope 4
    EXPECT_EQ(p.stats().stack_overflow, 2U);
    scope_entry e;
    EXPECT_EQ(p.find(5, e), status::not_found);
    EXPECT_EQ(get(4).exclusive, 36U);
    for (int i = 0; i < 3; ++i)
    {
        EXPECT_EQ(p.exit_at(50), status::ok);
    }
    EXPECT_EQ(p.exit_at(60), status::not_found);
    EXPECT_EQ(p.stats().unmatched_exit, 1U);
}

TEST_F(ProfilerTest, FullTableLeavesActivationUntrackedButTransparent)
{
    scope_entry small[2];
    frame st[4];
    profiler q;
    ASSERT_EQ(q.init(small, 2, st, 4), status::ok);
    ASSERT_EQ(q.enter_at(1, 0), status::ok);
    ASSERT_EQ(q.enter_at(2, 10), status::ok);
    EXPECT_EQ(q.enter_at(3, 20), status::no_space); // table full: untracked
    ASSERT_EQ(q.enter_at(2, 25), status::ok);       // known scope nested in untracked one
    ASSERT_EQ(q.exit_at(35), status::ok);
    ASSERT_EQ(q.exit_at(40), status::ok); // untracked (3)
    ASSERT_EQ(q.exit_at(45), status::ok); // 2
    ASSERT_EQ(q.exit_at(50), status::ok); // 1
    EXPECT_EQ(q.stats().table_full, 1U);
    scope_entry a;
    scope_entry b;
    ASSERT_EQ(q.find(1, a), status::ok);
    ASSERT_EQ(q.find(2, b), status::ok);
    // Exclusive totals still partition the root's inclusive time.
    EXPECT_EQ(a.exclusive + b.exclusive, 50U);
    EXPECT_EQ(b.calls, 2U);
    EXPECT_EQ(b.inclusive, 35U); // outer activation of 2 only (recursion through untracked)
}

TEST_F(ProfilerTest, ThirtyTwoBitCounterWraps)
{
    p.set_counter_bits(32);
    ASSERT_EQ(p.enter_at(1, 0xFFFFFFF0U), status::ok);
    ASSERT_EQ(p.exit_at(0x10U), status::ok);
    EXPECT_EQ(get(1).inclusive, 0x20U);
}

TEST_F(ProfilerTest, ClockDrivenEnterExitAndReset)
{
    clock_source clk{&fake_clock, nullptr, {}};
    profiler q;
    scope_entry t[4];
    frame s[2];
    EXPECT_EQ(q.init(t, 4, s, 2), status::ok);
    EXPECT_EQ(q.enter(1), status::unsupported);
    ASSERT_EQ(q.init(t, 4, s, 2, &clk), status::ok);
    g_now = 100;
    ASSERT_EQ(q.enter(9, "x", 33), status::ok);
    g_now = 103;
    q.exclude_begin();
    g_now = 110;
    q.exclude_end();
    g_now = 130;
    ASSERT_EQ(q.exit(), status::ok);
    scope_entry e;
    ASSERT_EQ(q.find(9, e), status::ok);
    EXPECT_EQ(e.inclusive, 23U);
    EXPECT_EQ(e.module_id, 33U);
    q.reset_totals();
    ASSERT_EQ(q.find(9, e), status::ok);
    EXPECT_EQ(e.calls, 0U);
    EXPECT_EQ(e.inclusive, 0U);
    std::size_t n = 0;
    for (std::size_t i = 0; i < q.capacity(); ++i)
    {
        n += q.read(i, e) == status::ok ? 1U : 0U;
    }
    EXPECT_EQ(n, 1U);
}

TEST_F(ProfilerTest, InitRejectsBadArguments)
{
    profiler q;
    EXPECT_EQ(q.init(nullptr, 4, stack, 4), status::invalid_argument);
    EXPECT_EQ(q.init(table, 0, stack, 4), status::invalid_argument);
    EXPECT_EQ(q.init(table, 4, stack, 0), status::invalid_argument);
}

TEST(Split64, ValueRoundTrip)
{
    split64 s;
    s.store(0x123456789ABCDEF0ULL);
    std::uint32_t g = 0;
    std::uint64_t val = 0;
    ASSERT_TRUE(s.load(val, &g));
    EXPECT_EQ(val, 0x123456789ABCDEF0ULL);
    EXPECT_EQ(g % 2U, 0U);
    EXPECT_EQ(s.generation(), g);
}

TEST_F(ProfilerTest, UnbalancedExclusionCountsAtomicallyAndResets)
{
    p.exclude_end_at(10);
    p.exclude_end_at(20);
    EXPECT_EQ(p.stats().exclusion_unbalanced, 2U);
    p.reset_totals();
    EXPECT_EQ(p.stats().exclusion_unbalanced, 0U);
}
