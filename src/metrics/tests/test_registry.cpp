// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/metrics/registry.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <string>

using namespace clio;
using namespace clio::metrics;

namespace
{
std::uint32_t fnv(const std::string& s)
{
    std::uint32_t h = 2166136261U;
    for (char c : s)
    {
        h ^= static_cast<std::uint8_t>(c);
        h *= 16777619U;
    }
    return h;
}

// docs/EVENT_FORMAT.md identity, computed independently from metric_identity().
std::uint32_t expected_id(const std::string& module, const std::string& text,
                          const std::string& sig)
{
    std::string b;
    b.push_back(5);
    b.push_back(2);
    b += module;
    b.push_back('\0');
    b += text;
    b.push_back('\0');
    b += sig;
    return fnv(b);
}

struct RegistryTest : ::testing::Test
{
    metric_slot slots[8];
    registry reg;
    void SetUp() override
    {
        ASSERT_EQ(reg.init(slots, 8), status::ok);
    }
    metric_snapshot snap(const handle_base& h)
    {
        std::size_t idx = 0;
        EXPECT_EQ(reg.find(h.slot()->id, idx), status::ok);
        metric_snapshot s;
        EXPECT_EQ(reg.snapshot(idx, s), status::ok);
        return s;
    }
};
} // namespace

TEST_F(RegistryTest, CounterCountsAndSaturates)
{
    metric_descriptor d{"rx", "packets", "net", metric_type::counter};
    counter c;
    ASSERT_EQ(reg.add(d, c), status::ok);
    c.inc();
    c.add(41);
    auto s = snap(c);
    EXPECT_EQ(s.value, 42);
    EXPECT_EQ(s.flags, 0);
    EXPECT_EQ(s.type, metric_type::counter);
    EXPECT_STREQ(s.name, "rx");
    EXPECT_EQ(s.module_id, module_id("net"));
    c.add(k_counter_max - 40); // 42 + max - 40 exceeds max
    s = snap(c);
    EXPECT_EQ(static_cast<std::uint64_t>(s.value), k_counter_max);
    EXPECT_EQ(s.flags & f_saturated, f_saturated);
    c.add(1);
    EXPECT_EQ(static_cast<std::uint64_t>(snap(c).value), k_counter_max);
}

TEST_F(RegistryTest, CounterWrapPolicyWrapsAndFlags)
{
    metric_descriptor d{"w", "", "net", metric_type::counter, overflow_policy::wrap};
    counter c;
    ASSERT_EQ(reg.add(d, c), status::ok);
    c.add(k_counter_max);
    EXPECT_EQ(snap(c).flags, 0);
    c.add(3);
    auto s = snap(c);
    EXPECT_EQ(s.value, 2); // (max + 3) mod (max + 1)
    EXPECT_EQ(s.flags, f_saturated);
}

TEST_F(RegistryTest, UpDownSaturatesBothWays)
{
    metric_descriptor d{"q", "", "net", metric_type::up_down};
    up_down_counter u;
    ASSERT_EQ(reg.add(d, u), status::ok);
    u.inc();
    u.inc();
    u.dec();
    u.add(-10);
    EXPECT_EQ(snap(u).value, -9);
    u.add(std::numeric_limits<std::int64_t>::min());
    EXPECT_EQ(snap(u).value, k_value_min);
    EXPECT_EQ(snap(u).flags, f_saturated);
    ASSERT_EQ(reg.reset_value(0), status::ok);
    EXPECT_EQ(snap(u).flags, 0);
    u.add(std::numeric_limits<std::int64_t>::max());
    u.add(std::numeric_limits<std::int64_t>::max());
    EXPECT_EQ(snap(u).value, k_value_max);
}

TEST_F(RegistryTest, GaugeHighWaterMinMax)
{
    gauge g;
    high_water hw;
    min_max mm;
    ASSERT_EQ(reg.add({"temp", "mC", "sys", metric_type::gauge}, g), status::ok);
    ASSERT_EQ(reg.add({"stack", "B", "sys", metric_type::high_water}, hw), status::ok);
    ASSERT_EQ(reg.add({"lat", "us", "sys", metric_type::min_max}, mm), status::ok);
    EXPECT_EQ(snap(hw).value, 0); // nothing recorded
    auto s = snap(mm);
    EXPECT_EQ(s.count, 0U);
    EXPECT_EQ(s.min, 0);
    EXPECT_EQ(s.max, 0);
    g.set(-40);
    g.set(25);
    hw.record(-5);
    EXPECT_EQ(snap(hw).value, -5);
    hw.record(100);
    hw.record(50);
    mm.record(7);
    mm.record(-3);
    mm.record(12);
    EXPECT_EQ(snap(g).value, 25);
    EXPECT_EQ(snap(hw).value, 100);
    s = snap(mm);
    EXPECT_EQ(s.min, -3);
    EXPECT_EQ(s.max, 12);
    EXPECT_EQ(s.count, 3U);
}

TEST_F(RegistryTest, HistogramExplicitBucketBoundaries)
{
    static constexpr std::int64_t bounds[] = {0, 10, 100};
    histogram_storage<3> store;
    metric_descriptor d{"lat", "us", "io", metric_type::histogram};
    d.bounds = bounds;
    d.bound_count = 3;
    histogram h;
    ASSERT_EQ(reg.add(d, h, store.buckets, 4), status::ok);
    for (std::int64_t v : {-5L, 0L, 1L, 10L, 11L, 100L, 101L, 1000000L})
    {
        h.record(v);
    }
    auto s = snap(h);
    ASSERT_EQ(s.bucket_count, 4);
    EXPECT_EQ(s.bounds[0], 0);
    EXPECT_EQ(s.bounds[3], std::numeric_limits<std::int64_t>::max());
    EXPECT_EQ(s.buckets[0], 2U); // -5, 0
    EXPECT_EQ(s.buckets[1], 2U); // 1, 10
    EXPECT_EQ(s.buckets[2], 2U); // 11, 100
    EXPECT_EQ(s.buckets[3], 2U); // 101, 1000000
    EXPECT_EQ(s.count, 8U);
    EXPECT_EQ(s.sum, -5 + 0 + 1 + 10 + 11 + 100 + 101 + 1000000);
}

TEST_F(RegistryTest, RejectsInvalidDescriptors)
{
    histogram h;
    histogram_storage<3> store;
    static constexpr std::int64_t unsorted[] = {10, 5, 20};
    static constexpr std::int64_t dup[] = {1, 1, 2};
    static constexpr std::int64_t with_max[] = {1, 2, std::numeric_limits<std::int64_t>::max()};
    metric_descriptor d{"h", "", "m", metric_type::histogram};
    d.bound_count = 3;
    d.bounds = unsorted;
    EXPECT_EQ(reg.add(d, h, store.buckets, 4), status::invalid_argument);
    d.bounds = dup;
    EXPECT_EQ(reg.add(d, h, store.buckets, 4), status::invalid_argument);
    d.bounds = with_max;
    EXPECT_EQ(reg.add(d, h, store.buckets, 4), status::invalid_argument);
    static constexpr std::int64_t ok_bounds[] = {1, 2, 3};
    d.bounds = ok_bounds;
    EXPECT_EQ(reg.add(d, h, store.buckets, 3), status::invalid_argument); // storage too small
    EXPECT_EQ(reg.add(d, h), status::invalid_argument);                   // no storage
    EXPECT_FALSE(h.valid());
    counter c;
    EXPECT_EQ(reg.add(d, c), status::invalid_argument); // handle type mismatch
    EXPECT_EQ(reg.add({"", "", "m", metric_type::counter}, c), status::invalid_argument);
    label bad[] = {{"k,", "v"}};
    metric_descriptor l{"c", "", "m", metric_type::counter};
    l.labels = bad;
    l.label_count = 1;
    EXPECT_EQ(reg.add(l, c), status::invalid_argument);
    EXPECT_EQ(reg.size(), 0U);
    EXPECT_EQ(reg.stats().rejected_invalid, 8U);
}

TEST_F(RegistryTest, DisabledDescriptorLeavesHandleInert)
{
    constexpr metric_descriptor off{};
    counter c;
    EXPECT_EQ(reg.add(off, c), status::disabled);
    EXPECT_FALSE(c.valid());
    c.inc(); // no effect, no crash
    EXPECT_EQ(reg.size(), 0U);
}

TEST_F(RegistryTest, DuplicateRegistrationReturnsSameSlotCollisionRejected)
{
    counter a;
    counter b;
    ASSERT_EQ(reg.add({"x", "", "m", metric_type::counter}, a), status::ok);
    ASSERT_EQ(reg.add({"x", "", "m", metric_type::counter}, b), status::ok);
    EXPECT_EQ(a.slot(), b.slot());
    EXPECT_EQ(reg.size(), 1U);
    // Same caller-defined id, different type: collision.
    gauge g;
    metric_descriptor d{"y", "", "m", metric_type::gauge};
    d.id = a.slot()->id;
    EXPECT_EQ(reg.add(d, g), status::invalid_argument);
}

TEST_F(RegistryTest, FullRegistryRejects)
{
    metric_slot two[2];
    registry r;
    ASSERT_EQ(r.init(two, 2), status::ok);
    counter c;
    EXPECT_EQ(r.add({"a", "", "m", metric_type::counter}, c), status::ok);
    EXPECT_EQ(r.add({"b", "", "m", metric_type::counter}, c), status::ok);
    EXPECT_EQ(r.add({"c", "", "m", metric_type::counter}, c), status::no_space);
    EXPECT_FALSE(c.valid());
    EXPECT_EQ(r.stats().rejected_full, 1U);
    metric_snapshot s;
    EXPECT_EQ(r.snapshot(2, s), status::not_found);
}

TEST_F(RegistryTest, IdentityMatchesDocumentedFormula)
{
    counter c;
    ASSERT_EQ(reg.add({"rx", "packets", "net", metric_type::counter}, c), status::ok);
    EXPECT_EQ(c.slot()->id, expected_id("net", "rx", "uiu"));
    min_max m;
    ASSERT_EQ(reg.add({"lat", "us", "net", metric_type::min_max}, m), status::ok);
    EXPECT_EQ(m.slot()->id, expected_id("net", "lat", "uiiu"));
    static constexpr std::int64_t b[] = {1, 2};
    histogram_storage<2> st;
    metric_descriptor hd{"h", "us", "net", metric_type::histogram};
    hd.bounds = b;
    hd.bound_count = 2;
    histogram h;
    ASSERT_EQ(reg.add(hd, h, st.buckets, 3), status::ok);
    EXPECT_EQ(h.slot()->id, expected_id("net", "h", "uuiuiuiuiu"));
}

TEST_F(RegistryTest, LabelledSeriesCardinalityCap)
{
    label l1[] = {{"if", "eth0"}, {"dir", "rx"}};
    label l2[] = {{"if", "eth1"}, {"dir", "rx"}};
    label l3[] = {{"if", "wlan0"}, {"dir", "rx"}};
    metric_descriptor d{"bytes", "B", "net", metric_type::counter};
    d.max_series = 2;
    d.label_count = 2;
    counter c1;
    counter c2;
    counter c3;
    d.labels = l1;
    ASSERT_EQ(reg.add(d, c1), status::ok);
    d.labels = l2;
    ASSERT_EQ(reg.add(d, c2), status::ok);
    d.labels = l3;
    EXPECT_EQ(reg.add(d, c3), status::no_space);
    EXPECT_EQ(reg.stats().rejected_cardinality, 1U);
    EXPECT_NE(c1.slot(), c2.slot());
    EXPECT_EQ(c1.slot()->id, expected_id("net", "bytes{if=eth0,dir=rx}", "uiu"));
    EXPECT_EQ(c2.slot()->id, expected_id("net", "bytes{if=eth1,dir=rx}", "uiu"));
    // Re-registering an existing label set is not a new series.
    d.labels = l1;
    counter again;
    EXPECT_EQ(reg.add(d, again), status::ok);
    EXPECT_EQ(again.slot(), c1.slot());
    // Too many labels.
    label many[CLIO_METRICS_MAX_LABELS + 1];
    for (auto& m : many)
    {
        m = {"k", "v"};
    }
    d.labels = many;
    d.label_count = CLIO_METRICS_MAX_LABELS + 1;
    EXPECT_EQ(reg.add(d, c3), status::invalid_argument);
}

TEST(MetricRate, KnownValuesAndErrors)
{
    std::int64_t r = 0;
    ASSERT_EQ(rate_milli_per_second(100, 0, 350, 2000, 1000, r), status::ok); // 250 in 2 s
    EXPECT_EQ(r, 125000);
    ASSERT_EQ(rate_milli_per_second(0, 0, 1, 3, 1, r), status::ok); // 1/3 per second
    EXPECT_EQ(r, 333);
    EXPECT_EQ(rate_milli_per_second(10, 5, 5, 6, 1000, r), status::corrupt);
    EXPECT_EQ(rate_milli_per_second(0, 5, 5, 5, 1000, r), status::invalid_argument);
    EXPECT_EQ(rate_milli_per_second(0, 0, 5, 5, 0, r), status::invalid_argument);
    EXPECT_EQ(rate_milli_per_second(0, 0, std::numeric_limits<std::uint64_t>::max(), 1, 1000, r),
              status::no_space);
}

TEST(MetricDelta, CounterAndHistogram)
{
    metric_snapshot a;
    metric_snapshot b;
    metric_snapshot d;
    a.id = b.id = 7;
    a.type = b.type = metric_type::histogram;
    a.bucket_count = b.bucket_count = 2;
    a.count = 3;
    b.count = 5;
    a.sum = 10;
    b.sum = 30;
    a.buckets[0] = 1;
    a.buckets[1] = 2;
    b.buckets[0] = 2;
    b.buckets[1] = 3;
    ASSERT_EQ(delta(a, b, d), status::ok);
    EXPECT_EQ(d.count, 2U);
    EXPECT_EQ(d.sum, 20);
    EXPECT_EQ(d.buckets[0], 1U);
    EXPECT_EQ(d.buckets[1], 1U);
    EXPECT_EQ(delta(b, a, d), status::corrupt);
    b.type = metric_type::gauge;
    EXPECT_EQ(delta(a, b, d), status::invalid_argument);
    a.type = metric_type::gauge;
    EXPECT_EQ(delta(a, b, d), status::invalid_argument);

    a.type = b.type = metric_type::histogram;
    a.bucket_count = b.bucket_count = static_cast<std::uint8_t>(CLIO_METRICS_MAX_BUCKETS + 1);
    EXPECT_EQ(delta(a, b, d), status::invalid_argument);
}

TEST_F(RegistryTest, HighWaterRecordsMinValueAccurately)
{
    high_water hw;
    ASSERT_EQ(reg.add({"hw_min", "", "m", metric_type::high_water}, hw), status::ok);
    metric_snapshot s;
    ASSERT_EQ(reg.snapshot(0, s), status::ok);
    EXPECT_EQ(s.value, 0);
    EXPECT_EQ(s.flags, 0U);

    hw.record(k_value_min);
    ASSERT_EQ(reg.snapshot(0, s), status::ok);
    EXPECT_EQ(s.value, k_value_min);
    EXPECT_EQ(s.flags, 0U);

    ASSERT_EQ(reg.reset_value(0), status::ok);
    ASSERT_EQ(reg.snapshot(0, s), status::ok);
    EXPECT_EQ(s.value, 0);
}
