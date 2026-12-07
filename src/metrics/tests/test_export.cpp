// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/metrics/export.hpp"

#include <gtest/gtest.h>

#include <vector>

using namespace clio;
using namespace clio::metrics;

namespace
{
struct rec
{
    wire::header h;
    std::vector<wire::arg_value> args;
};

std::vector<rec> drain(buffer::mpsc_ring& ring)
{
    std::vector<rec> out;
    for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
    {
        wire::parsed_record p{};
        EXPECT_EQ(wire::parse_record({v.data, v.size}, p), status::ok);
        rec r{p.h, {}};
        wire::reader rd(p.args.data, p.args.size);
        for (unsigned i = 0; i < p.h.argc; ++i)
        {
            wire::arg_value a;
            EXPECT_EQ(wire::read_arg(rd, a), status::ok);
            r.args.push_back(a);
        }
        EXPECT_EQ(rd.remaining(), 0U);
        out.push_back(r);
        ring.pop();
    }
    return out;
}

struct ExportTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[8192]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    metric_slot slots[8];
    registry reg;
    void SetUp() override
    {
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring), status::ok);
        ASSERT_EQ(reg.init(slots, 8), status::ok);
    }
};
} // namespace

TEST_F(ExportTest, EveryTypeEncodesContractArguments)
{
    counter c;
    gauge g;
    min_max m;
    histogram h;
    up_down_counter u;
    high_water hw;
    static constexpr std::int64_t b[] = {-1, 5};
    histogram_storage<2> st;
    ASSERT_EQ(reg.add({"c", "", "x", metric_type::counter}, c), status::ok);
    ASSERT_EQ(reg.add({"g", "", "x", metric_type::gauge}, g), status::ok);
    ASSERT_EQ(reg.add({"m", "", "x", metric_type::min_max}, m), status::ok);
    metric_descriptor hd{"h", "", "x", metric_type::histogram};
    hd.bounds = b;
    hd.bound_count = 2;
    ASSERT_EQ(reg.add(hd, h, st.buckets, 3), status::ok);
    ASSERT_EQ(reg.add({"u", "", "x", metric_type::up_down}, u), status::ok);
    ASSERT_EQ(reg.add({"hw", "", "x", metric_type::high_water}, hw), status::ok);
    c.add(k_counter_max);
    c.inc(); // saturated
    g.set(-7);
    m.record(4);
    m.record(-2);
    h.record(-3);
    h.record(5);
    h.record(6);
    u.add(-9);
    hw.record(33);
    const export_result r = export_all(lg, reg);
    EXPECT_EQ(r.exported, 6U);
    EXPECT_EQ(r.failed, 0U);
    auto recs = drain(ring);
    ASSERT_EQ(recs.size(), 6U);
    for (std::size_t i = 0; i < recs.size(); ++i)
    {
        EXPECT_EQ(recs[i].h.k, wire::kind::metric);
        EXPECT_EQ(recs[i].h.lvl, k_metric_level);
        EXPECT_EQ(recs[i].h.module, module_id("x"));
        EXPECT_EQ(recs[i].h.event_id, slots[i].id);
    }
    // counter: u 1, i value, u flags
    ASSERT_EQ(recs[0].args.size(), 3U);
    EXPECT_EQ(recs[0].args[0].u, 1U);
    EXPECT_EQ(recs[0].args[1].t, wire::tag::sint);
    EXPECT_EQ(static_cast<std::uint64_t>(recs[0].args[1].s), k_counter_max);
    EXPECT_EQ(recs[0].args[2].u, 1U);
    // gauge
    EXPECT_EQ(recs[1].args[0].u, 3U);
    EXPECT_EQ(recs[1].args[1].s, -7);
    EXPECT_EQ(recs[1].args[2].u, 0U);
    // min-max: u 5, i min, i max, u count
    ASSERT_EQ(recs[2].args.size(), 4U);
    EXPECT_EQ(recs[2].args[0].u, 5U);
    EXPECT_EQ(recs[2].args[1].s, -2);
    EXPECT_EQ(recs[2].args[2].s, 4);
    EXPECT_EQ(recs[2].args[3].u, 2U);
    // histogram: u 4, u count, i sum, u bucket_count, then (i bound, u count) pairs
    ASSERT_EQ(recs[3].args.size(), 4U + 2U * 3U);
    EXPECT_EQ(recs[3].args[0].u, 4U);
    EXPECT_EQ(recs[3].args[1].u, 3U);
    EXPECT_EQ(recs[3].args[2].s, 8);
    EXPECT_EQ(recs[3].args[3].u, 3U);
    EXPECT_EQ(recs[3].args[4].s, -1);
    EXPECT_EQ(recs[3].args[5].u, 1U);
    EXPECT_EQ(recs[3].args[6].s, 5);
    EXPECT_EQ(recs[3].args[7].u, 1U);
    EXPECT_EQ(recs[3].args[8].s, std::numeric_limits<std::int64_t>::max());
    EXPECT_EQ(recs[3].args[9].u, 1U);
    EXPECT_EQ(recs[4].args[0].u, 2U);
    EXPECT_EQ(recs[4].args[1].s, -9);
    EXPECT_EQ(recs[5].args[0].u, 6U);
    EXPECT_EQ(recs[5].args[1].s, 33);
}

TEST_F(ExportTest, OversizedHistogramRejectedNotTruncated)
{
    metric_snapshot s;
    s.type = metric_type::histogram;
    s.bucket_count = CLIO_METRICS_MAX_BUCKETS;
    for (auto& b : s.bounds)
    {
        b = std::numeric_limits<std::int64_t>::min();
    }
    for (auto& c : s.buckets)
    {
        c = std::numeric_limits<std::uint64_t>::max();
    }
    std::uint8_t small[32];
    std::size_t len = 0;
    std::uint8_t argc = 0;
    EXPECT_EQ(encode_payload(s, small, sizeof small, len, argc), status::no_space);
    if (CLIO_METRICS_MAX_BUCKETS * 22 + 40 > CLIO_MAX_EVENT_SIZE)
    {
        EXPECT_EQ(export_metric(lg, s), status::no_space);
        EXPECT_TRUE(drain(ring).empty());
    }
}

TEST_F(ExportTest, PeriodicExporterHonoursInterval)
{
    counter c;
    ASSERT_EQ(reg.add({"c", "", "x", metric_type::counter}, c), status::ok);
    periodic_exporter ex;
    EXPECT_EQ(ex.init(reg, lg, 0), status::invalid_argument);
    ASSERT_EQ(ex.init(reg, lg, 100), status::ok);
    EXPECT_EQ(ex.poll(5), status::ok);
    EXPECT_EQ(ex.poll(50), status::disabled);
    EXPECT_EQ(ex.poll(104), status::disabled);
    export_result r;
    EXPECT_EQ(ex.poll(105, &r), status::ok);
    EXPECT_EQ(r.exported, 1U);
    EXPECT_EQ(drain(ring).size(), 2U);
}

TEST_F(ExportTest, EncodePayloadRejectsExcessiveBucketCount)
{
    metric_snapshot s;
    s.type = metric_type::histogram;
    s.bucket_count = static_cast<std::uint8_t>(CLIO_METRICS_MAX_BUCKETS + 1);
    std::uint8_t buf[256];
    std::size_t len = 0;
    std::uint8_t argc = 0;
    EXPECT_EQ(encode_payload(s, buf, sizeof buf, len, argc), status::invalid_argument);
}
