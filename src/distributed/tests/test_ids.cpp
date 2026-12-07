// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/distributed/trace_context.hpp"
#include "test_rng.hpp"

#include <gtest/gtest.h>

#include <set>

using namespace clio;
using namespace clio::distributed;

namespace
{
int g_zero_calls = 0;
status zero_fill(void*, std::uint8_t* dst, std::size_t n) noexcept
{
    ++g_zero_calls;
    for (std::size_t i = 0; i < n; ++i)
    {
        dst[i] = 0;
    }
    return status::ok;
}
status failing_fill(void*, std::uint8_t*, std::size_t) noexcept
{
    return status::io_error;
}
// Zero on the first call, then 0x01 bytes.
int g_calls = 0;
status zero_then_ones(void*, std::uint8_t* dst, std::size_t n) noexcept
{
    for (std::size_t i = 0; i < n; ++i)
    {
        dst[i] = g_calls == 0 ? 0 : 1;
    }
    ++g_calls;
    return status::ok;
}
} // namespace

TEST(Ids, GenerationRequiresInjectedSource)
{
    trace_id t;
    span_id s;
    EXPECT_EQ(generate(random_source{}, t), status::unsupported);
    EXPECT_EQ(generate(random_source{&failing_fill, nullptr}, s), status::io_error);
    EXPECT_FALSE(t.valid());
    EXPECT_EQ(generate(random_source{&zero_fill, nullptr}, t), status::corrupt);
    EXPECT_EQ(g_zero_calls, 4);
    EXPECT_FALSE(t.valid());
    EXPECT_EQ(generate(random_source{&zero_then_ones, nullptr}, s), status::ok);
    EXPECT_TRUE(s.valid());
}

TEST(Ids, RandomIdsAreValidAndDistinct)
{
    clio_test::seeded_rng rng(1);
    std::set<std::uint64_t> seen;
    for (int i = 0; i < 1000; ++i)
    {
        span_id s;
        ASSERT_EQ(generate(rng.source(), s), status::ok);
        EXPECT_TRUE(s.valid());
        seen.insert(s.value());
    }
    EXPECT_EQ(seen.size(), 1000U);
}

TEST(Ids, SpanIdValueIsBigEndian)
{
    const span_id s = span_id::from_value(0x00f067aa0ba902b7ULL);
    EXPECT_EQ(s.bytes[0], 0x00);
    EXPECT_EQ(s.bytes[1], 0xf0);
    EXPECT_EQ(s.bytes[7], 0xb7);
    EXPECT_EQ(s.value(), 0x00f067aa0ba902b7ULL);
    EXPECT_FALSE(span_id::from_value(0).valid());
}

TEST(Ids, RootAndChildRelations)
{
    clio_test::seeded_rng rng(2);
    span_context root;
    ASSERT_EQ(start_root(rng.source(), true, root), status::ok);
    EXPECT_TRUE(root.valid());
    EXPECT_FALSE(root.parent.valid());
    EXPECT_TRUE(root.sampled());
    span_context child;
    ASSERT_EQ(start_child(rng.source(), root, child), status::ok);
    EXPECT_EQ(child.trace, root.trace);
    EXPECT_EQ(child.parent, root.span);
    EXPECT_FALSE(child.span == root.span);
    EXPECT_TRUE(child.sampled());
    EXPECT_FALSE(child.remote);
    span_context grandchild;
    ASSERT_EQ(start_child(rng.source(), child, grandchild), status::ok);
    EXPECT_EQ(grandchild.parent, child.span);
    EXPECT_EQ(start_child(rng.source(), span_context{}, grandchild), status::invalid_argument);
    span_context unsampled;
    ASSERT_EQ(start_root(rng.source(), false, unsampled), status::ok);
    EXPECT_FALSE(unsampled.sampled());
}

TEST(Ids, SessionIdentity)
{
    clio_test::seeded_rng rng(3);
    const std::uint8_t dev[] = {0xDE, 0xAD, 0xBE, 0xEF};
    session_identity s;
    ASSERT_EQ(make_session(rng.source(), dev, sizeof dev, 42, s), status::ok);
    EXPECT_EQ(s.device_id_len, 4);
    EXPECT_EQ(s.device_id[3], 0xEF);
    EXPECT_EQ(s.boot_id, 42U);
    EXPECT_TRUE(s.session_id.valid());
    std::uint8_t big[17]{};
    EXPECT_EQ(make_session(rng.source(), big, sizeof big, 1, s), status::invalid_argument);
    EXPECT_EQ(make_session(random_source{}, dev, sizeof dev, 1, s), status::unsupported);
}
