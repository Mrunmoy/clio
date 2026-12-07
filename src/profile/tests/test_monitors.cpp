// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/profile/profiler.hpp"

#include <gtest/gtest.h>

#include <random>
#include <vector>

using namespace clio;
using namespace clio::profile;

TEST(PeriodicMonitor, JitterDeadlineAndOverrun)
{
    periodic_monitor m;
    EXPECT_EQ(m.init(0, 10), status::invalid_argument);
    ASSERT_EQ(m.init(100, 60), status::ok);
    m.release(1000);
    m.complete(1040); // response 40
    m.release(1103);  // interval 103, jitter 3
    m.complete(1170); // response 67 > 60: miss
    m.release(1195);  // interval 92, jitter 8
    m.release(1300);  // overrun: previous still open; abandoned after 105 > 60: miss
    m.complete(1310);
    m.complete(1320); // no open job: ignored
    const auto& s = m.stats();
    EXPECT_EQ(s.activations, 4U);
    EXPECT_EQ(s.completions, 3U);
    EXPECT_EQ(s.deadline_misses, 2U);
    EXPECT_EQ(s.overruns, 1U);
    EXPECT_EQ(s.max_response, 67U);
    EXPECT_EQ(s.min_interval, 92U);
    EXPECT_EQ(s.max_interval, 105U);
    EXPECT_EQ(s.max_jitter, 8U);
    EXPECT_EQ(s.jitter_sum, 3U + 8U + 5U);
    EXPECT_EQ(s.jitter_samples, 3U);
}

TEST(PeriodicMonitor, ThirtyTwoBitWrap)
{
    periodic_monitor m;
    ASSERT_EQ(m.init(100, 100, 32), status::ok);
    m.release(0xFFFFFFC0U);
    m.complete(0x10U); // response 0x50
    m.release(0x24U);  // interval 100
    const auto& s = m.stats();
    EXPECT_EQ(s.max_response, 0x50U);
    EXPECT_EQ(s.max_jitter, 0U);
    EXPECT_EQ(s.deadline_misses, 0U);
}

namespace
{
int g_enters = 0;
int g_depth = 0;
std::uint32_t cs_enter(void*) noexcept
{
    ++g_enters;
    ++g_depth;
    return 7;
}
void cs_exit(void*, std::uint32_t) noexcept
{
    --g_depth;
}
} // namespace

TEST(Utilisation, IdleAccountingWithInterrupts)
{
    critical_section cs{&cs_enter, &cs_exit, nullptr};
    utilisation u;
    u.init(0, &cs);
    u.idle_enter(100);
    u.interrupt_enter(150); // interrupt while idle: busy
    u.interrupt_enter(160);
    u.interrupt_exit(170);
    u.interrupt_exit(200);
    u.idle_exit(400);
    std::uint32_t ppm = 0;
    ASSERT_EQ(u.sample(1000, ppm), status::ok);
    // idle = (150-100) + (400-200) = 250 of 1000
    EXPECT_EQ(ppm, 750000U);
    EXPECT_GT(g_enters, 0);
    EXPECT_EQ(g_depth, 0);
    // Idle period spanning the window boundary is split between windows.
    u.idle_enter(1500);
    ASSERT_EQ(u.sample(2000, ppm), status::ok);
    EXPECT_EQ(ppm, 500000U);
    u.idle_exit(2250);
    ASSERT_EQ(u.sample(3000, ppm), status::ok);
    EXPECT_EQ(ppm, 750000U);
    EXPECT_EQ(u.sample(3000, ppm), status::invalid_argument);
}

// Random idle/busy/interrupt timeline vs. a tick-by-tick model.
TEST(Utilisation, MatchesTickModel)
{
    std::mt19937 rng(77);
    for (int round = 0; round < 200; ++round)
    {
        utilisation u;
        u.init(0);
        std::uint64_t t = 0;
        bool idle = false;
        int irq = 0;
        std::uint64_t idle_ticks = 0;
        std::uint64_t window_start = 0;
        for (int i = 0; i < 200; ++i)
        {
            const std::uint64_t dt = rng() % 50;
            if (idle && irq == 0)
            {
                idle_ticks += dt;
            }
            t += dt;
            switch (rng() % 5)
            {
                case 0:
                    if (!idle)
                    {
                        u.idle_enter(t);
                        idle = true;
                    }
                    break;
                case 1:
                    if (idle && irq == 0)
                    {
                        u.idle_exit(t);
                        idle = false;
                    }
                    break;
                case 2:
                    u.interrupt_enter(t);
                    ++irq;
                    break;
                case 3:
                    if (irq > 0)
                    {
                        u.interrupt_exit(t);
                        --irq;
                    }
                    break;
                default:
                    if (t > window_start)
                    {
                        std::uint32_t ppm = 0;
                        ASSERT_EQ(u.sample(t, ppm), status::ok);
                        const std::uint64_t window = t - window_start;
                        const std::uint64_t want = (window - idle_ticks) * 1000000U / window;
                        ASSERT_EQ(ppm, want) << "round " << round << " step " << i;
                        window_start = t;
                        idle_ticks = 0;
                    }
                    break;
            }
        }
    }
}
