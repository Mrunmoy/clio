// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#define CLIO_MODULE_NAME storage
#include "clio/metrics.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <string>

extern "C" const std::uint8_t __start_clio_dict[]; // NOLINT
extern "C" const std::uint8_t __stop_clio_dict[];  // NOLINT

using namespace clio;
using namespace clio::metrics;

namespace
{
CLIO_METRIC_COUNTER(g_writes, "writes", "ops");
constexpr std::int64_t k_bounds[] = {100, 1000, 10000};
CLIO_METRIC_HISTOGRAM(g_write_lat, "write_latency", "us", k_bounds);

bool dict_lookup(std::uint32_t id, std::string& text, std::string& sig, std::string& fields)
{
    const std::uint8_t* p = __start_clio_dict;
    while (p + 17 <= __stop_clio_dict)
    {
        if (std::memcmp(p, "CLD1", 4) != 0)
        {
            ++p;
            continue;
        }
        const auto len = static_cast<std::uint16_t>(p[4] | (p[5] << 8));
        std::uint32_t eid = 0;
        std::memcpy(&eid, p + 8, 4);
        if (eid == id && p[6] == 5)
        {
            const char* s = reinterpret_cast<const char*>(p + 17);
            s += std::strlen(s) + 1; // module
            text = s;
            s += text.size() + 1;
            s += std::strlen(s) + 1; // file
            sig = s;
            s += sig.size() + 1;
            fields = s;
            return true;
        }
        p += len;
    }
    return false;
}
} // namespace

TEST(MetricsMacros, DescriptorIdentityMatchesRuntimeIdentityAndDictionary)
{
    static_assert(CLIO_METRICS_ENABLED(storage));
    EXPECT_STREQ(g_writes.name, "writes");
    EXPECT_STREQ(g_writes.module, "storage");
    EXPECT_EQ(g_writes.module_id, module_id("storage"));
    metric_descriptor runtime = g_writes;
    runtime.id = 0;
    EXPECT_EQ(g_writes.id, metric_identity(runtime));
    std::string text;
    std::string sig;
    std::string fields;
    ASSERT_TRUE(dict_lookup(g_writes.id, text, sig, fields));
    EXPECT_EQ(text, "writes");
    EXPECT_EQ(sig, "uiu");
    EXPECT_EQ(fields, "ops");

    metric_descriptor rh = g_write_lat;
    rh.id = 0;
    EXPECT_EQ(g_write_lat.id, metric_identity(rh));
    EXPECT_EQ(g_write_lat.bound_count, 3);
    ASSERT_TRUE(dict_lookup(g_write_lat.id, text, sig, fields));
    EXPECT_EQ(sig, "uuiuiuiuiuiu");
    EXPECT_EQ(fields, "us");
}

TEST(MetricsMacros, BlockScopeDeclarationsAndUpdateMacros)
{
    CLIO_METRIC_GAUGE(temp, "temperature", "mC");
    CLIO_METRIC_MIN_MAX(lat, "latency", "us");
    CLIO_METRIC_UP_DOWN(q, "queue", "items");
    CLIO_METRIC_HIGH_WATER(hw, "stack", "B");
    static constexpr std::int64_t b[] = {1};
    CLIO_METRIC_HISTOGRAM(h, "h", "", b);
    metric_slot slots[8];
    registry reg;
    ASSERT_EQ(reg.init(slots, 8), status::ok);
    counter w;
    gauge t;
    min_max m;
    up_down_counter u;
    high_water x;
    histogram hh;
    histogram_storage<1> hs;
    ASSERT_EQ(reg.add(g_writes, w), status::ok);
    ASSERT_EQ(reg.add(temp, t), status::ok);
    ASSERT_EQ(reg.add(lat, m), status::ok);
    ASSERT_EQ(reg.add(q, u), status::ok);
    ASSERT_EQ(reg.add(hw, x), status::ok);
    ASSERT_EQ(reg.add(h, hh, hs.buckets, 2), status::ok);
    CLIO_METRIC_INC(w);
    CLIO_METRIC_ADD(w, 4U);
    CLIO_METRIC_SET(t, 21500);
    CLIO_METRIC_RECORD(m, 5);
    CLIO_METRIC_RECORD(x, 9);
    CLIO_METRIC_RECORD(hh, 2);
    CLIO_METRIC_ADD(u, -2);
    metric_snapshot s;
    ASSERT_EQ(reg.snapshot(0, s), status::ok);
    EXPECT_EQ(s.value, 5);
    ASSERT_EQ(reg.snapshot(1, s), status::ok);
    EXPECT_EQ(s.value, 21500);
    ASSERT_EQ(reg.snapshot(3, s), status::ok);
    EXPECT_EQ(s.value, -2);
    ASSERT_EQ(reg.snapshot(5, s), status::ok);
    EXPECT_EQ(s.buckets[1], 1U);
}
