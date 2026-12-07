// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Randomized property tests against independent models, and concurrent exactness tests.

#include "clio/metrics/registry.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <random>
#include <thread>
#include <vector>

using namespace clio;
using namespace clio::metrics;

namespace
{
using i128 = __int128;

i128 clamp128(i128 v)
{
    return std::max<i128>(k_value_min, std::min<i128>(k_value_max, v));
}
} // namespace

// Histogram vs. sorted-array model: bucket i must equal the number of sorted values in
// (bounds[i-1], bounds[i]], found with std::upper_bound (a different algorithm from the
// implementation's binary search over bucket indices).
TEST(MetricsProperty, HistogramMatchesSortedArrayModel)
{
    std::mt19937_64 rng(2026);
    for (int round = 0; round < 200; ++round)
    {
        const std::size_t nb = 1 + rng() % (CLIO_METRICS_MAX_BUCKETS - 1);
        std::vector<std::int64_t> bounds;
        std::uniform_int_distribution<std::int64_t> bd(-1000, 1000);
        while (bounds.size() < nb)
        {
            const auto b = bd(rng);
            if (std::find(bounds.begin(), bounds.end(), b) == bounds.end())
            {
                bounds.push_back(b);
            }
        }
        std::sort(bounds.begin(), bounds.end());
        metric_slot slot[1];
        registry reg;
        ASSERT_EQ(reg.init(slot, 1), status::ok);
        std::atomic<word> buckets[CLIO_METRICS_MAX_BUCKETS];
        metric_descriptor d{"h", "", "p", metric_type::histogram};
        d.bounds = bounds.data();
        d.bound_count = static_cast<std::uint8_t>(nb);
        histogram h;
        ASSERT_EQ(reg.add(d, h, buckets, CLIO_METRICS_MAX_BUCKETS), status::ok);

        std::vector<std::int64_t> values;
        const int n = static_cast<int>(rng() % 500);
        std::uniform_int_distribution<std::int64_t> vd(-1200, 1200);
        for (int i = 0; i < n; ++i)
        {
            // Bias toward exact boundary values.
            const auto v = (rng() % 4 == 0) ? bounds[rng() % nb] : vd(rng);
            values.push_back(v);
            h.record(v);
        }
        std::sort(values.begin(), values.end());
        metric_snapshot s;
        ASSERT_EQ(reg.snapshot(0, s), status::ok);
        ASSERT_EQ(s.bucket_count, nb + 1);
        std::size_t prev = 0;
        for (std::size_t i = 0; i < nb; ++i)
        {
            const auto upto = static_cast<std::size_t>(
                std::upper_bound(values.begin(), values.end(), bounds[i]) - values.begin());
            EXPECT_EQ(s.buckets[i], upto - prev) << "round " << round << " bucket " << i;
            prev = upto;
        }
        EXPECT_EQ(s.buckets[nb], values.size() - prev);
        EXPECT_EQ(s.count, values.size());
        i128 sum = 0;
        for (auto v : values)
        {
            sum += v;
        }
        EXPECT_EQ(s.sum, static_cast<std::int64_t>(sum));
    }
}

// Saturation: random signed deltas near the limits, model in 128-bit arithmetic with clamping
// after every step.
TEST(MetricsProperty, UpDownSaturationMatchesClampModel)
{
    std::mt19937_64 rng(7);
    metric_slot slot[1];
    registry reg;
    ASSERT_EQ(reg.init(slot, 1), status::ok);
    up_down_counter u;
    ASSERT_EQ(reg.add({"u", "", "p", metric_type::up_down}, u), status::ok);
    i128 model = 0;
    bool model_flag = false;
    for (int i = 0; i < 100000; ++i)
    {
        std::int64_t d = 0;
        switch (rng() % 4)
        {
            case 0: d = static_cast<std::int64_t>(rng()); break; // any int64
            case 1: d = static_cast<std::int64_t>(rng() % 1000) - 500; break;
            case 2: d = k_value_max; break;
            default: d = k_value_min; break;
        }
        const i128 next = model + d;
        if (next != clamp128(next))
        {
            model_flag = true;
        }
        model = clamp128(next);
        u.add(d);
        metric_snapshot s;
        ASSERT_EQ(reg.snapshot(0, s), status::ok);
        ASSERT_EQ(s.value, static_cast<std::int64_t>(model)) << "step " << i;
        ASSERT_EQ((s.flags & f_saturated) != 0, model_flag);
    }
}

TEST(MetricsProperty, CounterSaturationMatchesModel)
{
    std::mt19937_64 rng(99);
    for (int round = 0; round < 50; ++round)
    {
        metric_slot slot[1];
        registry reg;
        ASSERT_EQ(reg.init(slot, 1), status::ok);
        counter c;
        ASSERT_EQ(reg.add({"c", "", "p", metric_type::counter}, c), status::ok);
        i128 model = 0;
        for (int i = 0; i < 200; ++i)
        {
            const std::uint64_t n = (rng() % 3 == 0) ? rng() : rng() % 100;
            c.add(n);
            model = std::min<i128>(model + n, static_cast<i128>(k_counter_max));
        }
        metric_snapshot s;
        ASSERT_EQ(reg.snapshot(0, s), status::ok);
        EXPECT_EQ(static_cast<i128>(s.value), model);
    }
}

// Concurrent updates from threads: exact totals after join.
TEST(MetricsProperty, ConcurrentUpdatesExactTotals)
{
    constexpr int k_threads = 8;
    constexpr int k_per_thread = 50000;
    metric_slot slots[4];
    registry reg;
    ASSERT_EQ(reg.init(slots, 4), status::ok);
    counter c;
    up_down_counter u;
    min_max mm;
    histogram h;
    static constexpr std::int64_t bounds[] = {10, 20, 30};
    histogram_storage<3> st;
    ASSERT_EQ(reg.add({"c", "", "p", metric_type::counter}, c), status::ok);
    ASSERT_EQ(reg.add({"u", "", "p", metric_type::up_down}, u), status::ok);
    ASSERT_EQ(reg.add({"m", "", "p", metric_type::min_max}, mm), status::ok);
    metric_descriptor hd{"h", "", "p", metric_type::histogram};
    hd.bounds = bounds;
    hd.bound_count = 3;
    ASSERT_EQ(reg.add(hd, h, st.buckets, 4), status::ok);

    std::vector<std::thread> threads;
    for (int t = 0; t < k_threads; ++t)
    {
        threads.emplace_back(
            [&, t]
            {
                for (int i = 0; i < k_per_thread; ++i)
                {
                    c.add(static_cast<std::uint64_t>(t + 1));
                    u.add((i % 2 == 0) ? 3 : -1);
                    mm.record(t * 1000 + i % 1000);
                    h.record(i % 40);
                }
            });
    }
    for (auto& th : threads)
    {
        th.join();
    }
    metric_snapshot s;
    ASSERT_EQ(reg.snapshot(0, s), status::ok);
    EXPECT_EQ(s.value, static_cast<std::int64_t>(k_per_thread) * (k_threads * (k_threads + 1) / 2));
    ASSERT_EQ(reg.snapshot(1, s), status::ok);
    EXPECT_EQ(s.value, static_cast<std::int64_t>(k_threads) * k_per_thread);
    ASSERT_EQ(reg.snapshot(2, s), status::ok);
    EXPECT_EQ(s.min, 0);
    EXPECT_EQ(s.max, (k_threads - 1) * 1000 + 999);
    EXPECT_EQ(s.count, static_cast<std::uint64_t>(k_threads) * k_per_thread);
    ASSERT_EQ(reg.snapshot(3, s), status::ok);
    const std::uint64_t per_bucket_cycle = k_per_thread / 40;
    EXPECT_EQ(s.buckets[0], k_threads * per_bucket_cycle * 11); // 0..10
    EXPECT_EQ(s.buckets[1], k_threads * per_bucket_cycle * 10); // 11..20
    EXPECT_EQ(s.buckets[2], k_threads * per_bucket_cycle * 10); // 21..30
    EXPECT_EQ(s.buckets[3], k_threads * per_bucket_cycle * 9);  // 31..39
    EXPECT_EQ(s.count, static_cast<std::uint64_t>(k_threads) * k_per_thread);
}

// Concurrent registration of distinct metrics: every add succeeds exactly once.
TEST(MetricsProperty, ConcurrentRegistrationClaimsDistinctSlots)
{
    constexpr int k_threads = 4;
    constexpr int k_each = 8;
    static metric_slot slots[k_threads * k_each];
    registry reg;
    ASSERT_EQ(reg.init(slots, k_threads * k_each), status::ok);
    static char names[k_threads * k_each][8];
    for (int i = 0; i < k_threads * k_each; ++i)
    {
        std::snprintf(names[i], sizeof names[i], "m%d", i);
    }
    std::vector<std::thread> threads;
    std::atomic<int> failures{0};
    for (int t = 0; t < k_threads; ++t)
    {
        threads.emplace_back(
            [&, t]
            {
                for (int i = 0; i < k_each; ++i)
                {
                    counter c;
                    if (reg.add({names[t * k_each + i], "", "p", metric_type::counter}, c) !=
                        status::ok)
                    {
                        ++failures;
                    }
                    c.inc();
                }
            });
    }
    for (auto& th : threads)
    {
        th.join();
    }
    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(reg.size(), static_cast<std::size_t>(k_threads * k_each));
    for (std::size_t i = 0; i < reg.size(); ++i)
    {
        metric_snapshot s;
        ASSERT_EQ(reg.snapshot(i, s), status::ok);
        EXPECT_EQ(s.value, 1);
    }
}

TEST(MetricsProperty, RateMatchesWideArithmetic)
{
    std::mt19937_64 rng(5);
    for (int i = 0; i < 100000; ++i)
    {
        const std::uint64_t pv = rng() >> (rng() % 64);
        const std::uint64_t dv = rng() >> (rng() % 64);
        const std::uint64_t pt = rng() >> 2;
        const std::uint64_t dt = 1 + (rng() >> (2 + rng() % 62));
        const std::uint64_t f = 1 + (rng() >> (rng() % 64));
        if (pv + dv < pv || pt + dt < pt)
        {
            continue;
        }
        std::int64_t out = 0;
        const status st = rate_milli_per_second(pv, pt, pv + dv, pt + dt, f, out);
        const unsigned __int128 num = static_cast<unsigned __int128>(dv) * f * 1000U;
        const unsigned __int128 want = num / dt;
        if (f > std::numeric_limits<std::uint64_t>::max() / 1000U ||
            want > static_cast<unsigned __int128>(std::numeric_limits<std::int64_t>::max()) ||
            (dv / dt) * static_cast<unsigned __int128>(f) * 1000U >
                std::numeric_limits<std::uint64_t>::max())
        {
            EXPECT_EQ(st, status::no_space);
            continue;
        }
        ASSERT_EQ(st, status::ok);
        ASSERT_EQ(static_cast<unsigned __int128>(out), want);
    }
}
