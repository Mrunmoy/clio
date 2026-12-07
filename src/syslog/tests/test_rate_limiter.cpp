// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/syslog/rate_limiter.hpp"

#include <gtest/gtest.h>

#include <random>

using namespace clio;
using namespace clio::syslog;

namespace
{
struct fake_clock
{
    std::uint64_t now = 0;
    clock_source src(std::uint64_t hz, std::uint8_t bits = 64)
    {
        return clock_source{
            [](void* c) noexcept { return static_cast<fake_clock*>(c)->now; }, this,
            clock_domain{1, clock_kind::monotonic, sync_state::unknown, bits, hz, 0}};
    }
};
} // namespace

TEST(TokenBucket, RejectsBadConfiguration)
{
    fake_clock fc;
    token_bucket tb;
    clock_source no_freq = fc.src(0);
    EXPECT_EQ(tb.init(&no_freq, 1, 1), status::invalid_argument);
    clock_source c = fc.src(1000);
    EXPECT_EQ(tb.init(&c, 0, 1), status::invalid_argument);
    EXPECT_EQ(tb.init(&c, 1, 0), status::invalid_argument);
    EXPECT_EQ(tb.init(nullptr, 1, 1), status::invalid_argument);
}

TEST(TokenBucket, BurstThenSteadyRate)
{
    fake_clock fc;
    clock_source c = fc.src(1000);
    token_bucket tb;
    ASSERT_EQ(tb.init(&c, 10, 5), status::ok);
    for (int i = 0; i < 5; ++i)
    {
        EXPECT_TRUE(tb.try_acquire());
    }
    EXPECT_FALSE(tb.try_acquire());
    fc.now += 99;
    EXPECT_FALSE(tb.try_acquire());
    fc.now += 1;
    EXPECT_TRUE(tb.try_acquire());
    fc.now += 1000000;
    EXPECT_EQ(tb.available(), 0U);
    for (int i = 0; i < 5; ++i)
    {
        EXPECT_TRUE(tb.try_acquire());
    }
    EXPECT_FALSE(tb.try_acquire());
    EXPECT_EQ(tb.suppressed(), 3U);
}

TEST(TokenBucket, FractionalRefillIsExactAgainstModel)
{
    // Model: tokens granted by time t = floor(t * rate / hz) when the bucket never fills.
    std::mt19937 rng(3);
    fake_clock fc;
    clock_source c = fc.src(1000);
    token_bucket tb;
    ASSERT_EQ(tb.init(&c, 3, 1000000), status::ok);
    for (int i = 0; i < 1000000; ++i)
    {
        ASSERT_TRUE(tb.try_acquire());
    }
    std::uint64_t taken = 0;
    for (int i = 0; i < 5000; ++i)
    {
        fc.now += rng() % 700;
        while (tb.try_acquire())
        {
            ++taken;
        }
        ASSERT_EQ(taken, fc.now * 3 / 1000);
    }
}

TEST(TokenBucket, NarrowCounterWraps)
{
    fake_clock fc;
    fc.now = 0xFFF0;
    clock_source c = fc.src(1000, 16);
    token_bucket tb;
    ASSERT_EQ(tb.init(&c, 100, 1), status::ok);
    EXPECT_TRUE(tb.try_acquire());
    EXPECT_FALSE(tb.try_acquire());
    fc.now = 0x000A; // 26 ticks later, across the 16-bit wrap
    EXPECT_TRUE(tb.try_acquire());
}

TEST(TokenBucket, HugeElapsedSaturatesInsteadOfOverflowing)
{
    fake_clock fc;
    clock_source c = fc.src(1000000000);
    token_bucket tb;
    ASSERT_EQ(tb.init(&c, 4000000000U, 3), status::ok);
    for (int i = 0; i < 3; ++i)
    {
        EXPECT_TRUE(tb.try_acquire());
    }
    fc.now = ~std::uint64_t{0} / 2;
    EXPECT_EQ(tb.available(), 0U);
    EXPECT_TRUE(tb.try_acquire());
    EXPECT_EQ(tb.available(), 2U);
}

TEST(TokenBucket, CounterBitsZeroTreatedAs64Bit)
{
    fake_clock fc;
    fc.now = 1000;
    clock_source c = fc.src(1000, 0);
    token_bucket tb;
    ASSERT_EQ(tb.init(&c, 10, 1), status::ok);
    EXPECT_TRUE(tb.try_acquire());
    EXPECT_FALSE(tb.try_acquire());
    fc.now += 100; // 0.1 s -> 1 token
    EXPECT_TRUE(tb.try_acquire());
}
