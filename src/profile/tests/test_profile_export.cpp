// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/profile/export.hpp"

#include <gtest/gtest.h>

using namespace clio;
using namespace clio::profile;

TEST(ProfileExport, OneRecordPerMeasuredScope)
{
    alignas(8) static std::uint8_t mem[4096];
    buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
    log::logger lg;
    ASSERT_EQ(lg.init(ring), status::ok);
    scope_entry table[8];
    frame stack[4];
    profiler p;
    ASSERT_EQ(p.init(table, 8, stack, 4), status::ok);
    ASSERT_EQ(p.enter_at(0xAABBCCDDU, 0, "a", 77), status::ok);
    ASSERT_EQ(p.enter_at(0x11U, 100, "b", 77), status::ok);
    ASSERT_EQ(p.exit_at(400), status::ok);
    ASSERT_EQ(p.exit_at(1000), status::ok);
    const auto r = export_all(lg, p);
    EXPECT_EQ(r.exported, 2U);
    EXPECT_EQ(r.failed, 0U);
    int seen = 0;
    for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
    {
        wire::parsed_record rec{};
        ASSERT_EQ(wire::parse_record({v.data, v.size}, rec), status::ok);
        EXPECT_EQ(rec.h.k, wire::kind::profile);
        EXPECT_EQ(rec.h.module, 77);
        EXPECT_EQ(rec.h.lvl, k_profile_level);
        ASSERT_EQ(rec.h.argc, 5);
        wire::reader rd(rec.args.data, rec.args.size);
        std::uint64_t vals[5];
        for (auto& x : vals)
        {
            wire::arg_value a;
            ASSERT_EQ(wire::read_arg(rd, a), status::ok);
            EXPECT_EQ(a.t, wire::tag::uint);
            x = a.u;
        }
        EXPECT_EQ(vals[0], rec.h.event_id);
        if (rec.h.event_id == 0xAABBCCDDU)
        {
            EXPECT_EQ(vals[1], 1U);
            EXPECT_EQ(vals[2], 1000U);
            EXPECT_EQ(vals[3], 700U);
            EXPECT_EQ(vals[4], 1000U);
        }
        else
        {
            EXPECT_EQ(vals[2], 300U);
        }
        ++seen;
        ring.pop();
    }
    EXPECT_EQ(seen, 2);
}
