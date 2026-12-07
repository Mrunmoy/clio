// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#define CLIO_MODULE_NAME storage
#include "clio/distributed.hpp"
#include "test_rng.hpp"

#include <gtest/gtest.h>

#include <cstring>

using namespace clio;
using namespace clio::distributed;

extern "C" const std::uint8_t __start_clio_dict[]; // NOLINT
extern "C" const std::uint8_t __stop_clio_dict[];  // NOLINT

namespace
{
int g_evals = 0;
[[maybe_unused]] const span_context& count_ctx(const span_context& c)
{
    ++g_evals;
    return c;
}

bool has_dict(std::uint32_t id)
{
    for (const std::uint8_t* p = __start_clio_dict; p + 17 <= __stop_clio_dict;)
    {
        if (std::memcmp(p, "CLD1", 4) != 0)
        {
            ++p;
            continue;
        }
        std::uint32_t eid = 0;
        std::memcpy(&eid, p + 8, 4);
        if (eid == id)
        {
            return true;
        }
        p += p[4] | (p[5] << 8);
    }
    return false;
}
} // namespace

TEST(DistributedExport, SpanRecordPayload)
{
    alignas(8) static std::uint8_t mem[2048];
    buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
    log::logger lg;
    ASSERT_EQ(lg.init(ring), status::ok);
    log::install(&lg);
    clio_test::seeded_rng rng(9);
    span_context root;
    span_context child;
    ASSERT_EQ(start_root(rng.source(), true, root), status::ok);
    ASSERT_EQ(start_child(rng.source(), root, child), status::ok);
    child.flags = 0xFF; // unknown flags are not exported
    CLIO_DISTRIBUTED_SPAN("rpc", count_ctx(child));
    EXPECT_EQ(g_evals, 1);
    EXPECT_EQ(emit_span(lg, ::clio::detail::site{1, 2, 0, wire::kind::trace}, span_context{}),
              status::invalid_argument);
    log::install(nullptr);

    auto v = ring.peek();
    ASSERT_NE(v.data, nullptr);
    wire::parsed_record p{};
    ASSERT_EQ(wire::parse_record({v.data, v.size}, p), status::ok);
    EXPECT_EQ(p.h.k, wire::kind::trace);
    EXPECT_EQ(p.h.module, module_id("storage"));
    EXPECT_TRUE(has_dict(p.h.event_id));
    ASSERT_EQ(p.h.argc, 5);
    wire::reader r(p.args.data, p.args.size);
    wire::arg_value a;
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.u, 40U);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.t, wire::tag::bytes);
    ASSERT_EQ(a.b.size, 16U);
    EXPECT_EQ(std::memcmp(a.b.data, child.trace.bytes, 16), 0);
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.u, child.span.value());
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.u, root.span.value());
    ASSERT_EQ(wire::read_arg(r, a), status::ok);
    EXPECT_EQ(a.u, 1U);
    ring.pop();
    EXPECT_EQ(ring.peek().data, nullptr);
}

TEST(DistributedExport, CompiledOutModuleDoesNotEvaluateContext)
{
    g_evals = 0;
    [[maybe_unused]] span_context c; // referenced only inside the compiled-out macro
    CLIO_DISTRIBUTED_SPAN_M(network, "x", count_ctx(c)); // network: TRACE OFF
    EXPECT_EQ(g_evals, 0);
}
