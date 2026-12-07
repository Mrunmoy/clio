// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/core/clock.hpp"
#include "clio/core/descriptor.hpp"
#include "clio/core/hash.hpp"
#include "clio/core/types.hpp"

#include <gtest/gtest.h>

using namespace clio;

TEST(Core, Fnv1aReferenceVectors)
{
    // FNV-1a 32 test vectors (Fowler/Noll/Vo reference test suite).
    static_assert(fnv1a("", 0) == 0x811c9dc5U);
    static_assert(fnv1a("a", 1) == 0xe40c292cU);
    static_assert(fnv1a("foobar", 6) == 0xbf9cf968U);
    SUCCEED();
}

TEST(Core, ModuleIdNeverZeroAndStable)
{
    constexpr auto a = module_id("storage");
    constexpr auto b = module_id("storage");
    static_assert(a == b);
    static_assert(a != 0);
    EXPECT_NE(module_id("storage"), module_id("network"));
}

TEST(Core, SyslogSeverityMapping)
{
    EXPECT_EQ(to_syslog_severity(level::emergency), 0);
    EXPECT_EQ(to_syslog_severity(level::warning), 4);
    EXPECT_EQ(to_syslog_severity(level::debug), 7);
    EXPECT_EQ(to_syslog_severity(level::trace), 7);
    for (std::uint8_t s = 0; s < 8; ++s)
    {
        EXPECT_EQ(to_syslog_severity(from_syslog_severity(s)), s);
    }
}

TEST(Core, CounterExtenderHandlesWrap)
{
    counter_extender e(16);
    EXPECT_EQ(e.extend(0xFFF0), 0xFFF0U);
    EXPECT_EQ(e.extend(0x0005), 0x10005U);
    EXPECT_EQ(e.extend(0x8000), 0x18000U);
    EXPECT_EQ(e.extend(0x0001), 0x20001U);
}

TEST(Core, CounterExtender32BitModel)
{
    // Independent model: accumulate deltas modulo 2^32 with plain 64-bit arithmetic.
    counter_extender e(32);
    std::uint64_t truth = 0;
    std::uint64_t step = 0x3FFFFFFF;
    for (int i = 0; i < 1000; ++i)
    {
        truth += step;
        ASSERT_EQ(e.extend(truth & 0xFFFFFFFFULL), truth);
        step = (step * 2654435761ULL) % 0x7FFFFFFFULL;
    }
}

TEST(Core, StatusNames)
{
    EXPECT_STREQ(to_string(status::ok), "ok");
    EXPECT_STREQ(to_string(level::warning), "WARNING");
    EXPECT_TRUE(ok(status::truncated));
    EXPECT_FALSE(ok(status::no_space));
}

TEST(Core, DescriptorMakeProducesValidLayout)
{
    using desc_t = detail::descriptor<wire::kind::log, "mod", CLIO_LEVEL_EMERGENCY, "hello {}",
                                      "file.cpp", 42, detail::type_list<std::uint32_t>, "">;
    constexpr auto bytes = desc_t::make();
    static_assert(bytes[0] == 'C' && bytes[1] == 'L' && bytes[2] == 'D' && bytes[3] == '1');
    static_assert(bytes[7] == CLIO_LEVEL_EMERGENCY);
    static_assert(bytes[16] == 1); // sig::count
    EXPECT_EQ(bytes.size(), desc_t::size);
}

