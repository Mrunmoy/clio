// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/distributed/clock_order.hpp"

#include <gtest/gtest.h>

#include <random>

using namespace clio;
using namespace clio::distributed;

namespace
{
time_estimate rt(std::uint64_t key, std::int64_t ns, std::uint32_t u,
                 sync_state s = sync_state::synchronised)
{
    time_estimate e;
    e.clock_key = key;
    e.domain_id = 1;
    e.kind = clock_kind::realtime_unix;
    e.sync = s;
    e.ns = ns;
    e.uncertainty_ns = u;
    return e;
}
} // namespace

TEST(ClockOrder, SameClockComparesDirectly)
{
    time_estimate a = rt(1, 100, k_uncertainty_unknown, sync_state::unsynchronised);
    time_estimate b = a;
    b.ns = 101;
    EXPECT_EQ(compare(a, b), order::before);
    EXPECT_EQ(compare(b, a), order::after);
    EXPECT_EQ(compare(a, a), order::concurrent_unknown);
}

TEST(ClockOrder, DifferentDevicesNeedDisjointUncertainty)
{
    EXPECT_EQ(compare(rt(1, 1000, 100), rt(2, 1300, 100)), order::before);
    EXPECT_EQ(compare(rt(1, 1300, 100), rt(2, 1000, 100)), order::after);
    EXPECT_EQ(compare(rt(1, 1000, 100), rt(2, 1200, 100)), order::concurrent_unknown); // touch
    EXPECT_EQ(compare(rt(1, 1000, 100), rt(2, 1150, 100)), order::concurrent_unknown);
    EXPECT_EQ(compare(rt(1, 1000, 0), rt(2, 1000, 0)), order::concurrent_unknown);
    EXPECT_EQ(compare(rt(1, 1000, 0), rt(2, 1001, 0)), order::before);
    EXPECT_EQ(compare(rt(1, 1000, 100, sync_state::holdover), rt(2, 5000, 100)), order::before);
}

TEST(ClockOrder, UnsynchronisedOrUnknownNeverOrdered)
{
    EXPECT_EQ(compare(rt(1, 0, 1, sync_state::unsynchronised), rt(2, 1000000000, 1)),
              order::concurrent_unknown);
    EXPECT_EQ(compare(rt(1, 0, 1, sync_state::unknown), rt(2, 1000000000, 1)),
              order::concurrent_unknown);
    EXPECT_EQ(compare(rt(1, 0, k_uncertainty_unknown), rt(2, 1000000000, 1)),
              order::concurrent_unknown);
    time_estimate mono = rt(1, 0, 1);
    mono.kind = clock_kind::monotonic;
    EXPECT_EQ(compare(mono, rt(2, 1000000000, 1)), order::concurrent_unknown);
    // Same device, different domain without a common time scale: no mapping between them.
    time_estimate other = rt(1, 5, 1);
    other.domain_id = 2;
    other.kind = clock_kind::monotonic;
    EXPECT_EQ(compare(rt(1, 1000000, 1), other), order::concurrent_unknown);
    // Two synchronised UTC domains of one device share a time scale and can be ordered.
    other.kind = clock_kind::realtime_unix;
    EXPECT_EQ(compare(rt(1, 1000000, 1), other), order::after);
}

TEST(ClockOrder, ExtremeValuesDoNotOverflow)
{
    EXPECT_EQ(compare(rt(1, INT64_MIN, 0xFFFFFFFE), rt(2, INT64_MAX, 0xFFFFFFFE)), order::before);
    EXPECT_EQ(compare(rt(1, INT64_MAX, 0xFFFFFFFE), rt(2, INT64_MAX - 1, 0xFFFFFFFE)),
              order::concurrent_unknown);
}

TEST(ClockOrder, ToEstimateScalesTicks)
{
    clock_domain d{3, clock_kind::monotonic, sync_state::synchronised, 32, 32768, 500};
    time_estimate e;
    ASSERT_EQ(to_estimate(d, 9, 32768 * 3 + 16384, e), status::ok);
    EXPECT_EQ(e.ns, 3500000000);
    EXPECT_EQ(e.uncertainty_ns, 500U);
    EXPECT_EQ(e.clock_key, 9U);
    d.sync = sync_state::unsynchronised;
    ASSERT_EQ(to_estimate(d, 9, 1, e), status::ok);
    EXPECT_EQ(e.uncertainty_ns, k_uncertainty_unknown);
    d.frequency_hz = 0;
    EXPECT_EQ(to_estimate(d, 9, 1, e), status::unsupported);
    clock_domain r{1, clock_kind::realtime_unix, sync_state::synchronised, 64, 0, 20};
    ASSERT_EQ(to_estimate(r, 1, 1700000000123456789ULL, e), status::ok);
    EXPECT_EQ(e.ns, 1700000000123456789LL);
    EXPECT_EQ(to_estimate(r, 1, ~0ULL, e), status::no_space);
    clock_domain fast{1, clock_kind::monotonic, sync_state::synchronised, 64, 1, 0};
    EXPECT_EQ(to_estimate(fast, 1, ~0ULL, e), status::no_space);
}

// Soundness: with true times T and measurements whose error is within the stated uncertainty,
// compare() may answer concurrent_unknown but never contradicts the true order.
TEST(ClockOrder, NeverContradictsTruthProperty)
{
    std::mt19937_64 rng(8);
    int ordered = 0;
    for (int i = 0; i < 200000; ++i)
    {
        const std::int64_t ta = static_cast<std::int64_t>(rng() % 1000000);
        const std::int64_t tb = static_cast<std::int64_t>(rng() % 1000000);
        const auto ua = static_cast<std::uint32_t>(rng() % 50000);
        const auto ub = static_cast<std::uint32_t>(rng() % 50000);
        const auto ea = static_cast<std::int64_t>(rng() % (2ULL * ua + 1)) - ua;
        const auto eb = static_cast<std::int64_t>(rng() % (2ULL * ub + 1)) - ub;
        const order o = compare(rt(1, ta + ea, ua), rt(2, tb + eb, ub));
        if (o == order::before)
        {
            ASSERT_LT(ta, tb);
            ++ordered;
        }
        else if (o == order::after)
        {
            ASSERT_GT(ta, tb);
            ++ordered;
        }
    }
    EXPECT_GT(ordered, 100000);
}
