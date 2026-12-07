// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/trace/hooks.hpp"
#include "clio/trace/tracer.hpp"
#include "trace_test_util.hpp"

#include <gtest/gtest.h>

using namespace clio;
namespace hk = clio::trace::hooks;

namespace
{
std::uint8_t g_core = 0;
std::uint8_t core_fn(void*) noexcept
{
    return g_core;
}

struct HookTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[1U << 14]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    context_source cs{nullptr, &core_fn, nullptr, nullptr, nullptr};

    void SetUp() override
    {
        trace::reset();
        g_core = 0;
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring), status::ok);
        trace::install(&lg);
        trace::set_context_source(&cs);
    }
    void TearDown() override
    {
        trace::reset();
    }
};

struct expected_hook
{
    std::uint32_t op;
    const char* name;
    const char* sig;
    std::vector<std::uint64_t> uargs; // unsigned arguments after op, in order
};
} // namespace

TEST_F(HookTest, EveryHookEmitsContractPayload)
{
    hk::task_switch_in(5);
    hk::task_switch_out(5, trace::switch_reason::blocked);
    hk::task_delete(9);
    hk::isr_enter(33);
    hk::isr_exit(33);
    hk::block(5, 700);
    hk::wakeup(5, 700);
    hk::lock_acquire(11);
    hk::lock_release(11);
    hk::queue_send(12, 3);
    hk::queue_receive(12, 2);
    hk::dma_submit(1, 77, 512);
    hk::dma_complete(1, 77, 0);
    hk::timer_expire(4);
    hk::state_change(2, 6);
    hk::deferred_run(8);

    const std::vector<expected_hook> want = {
        {16, "task_switch_in", "uu", {5}},        {17, "task_switch_out", "uuu", {5, 1}},
        {19, "task_delete", "uu", {9}},           {20, "interrupt_enter", "uu", {33}},
        {21, "interrupt_exit", "uu", {33}},       {22, "block", "uuu", {5, 700}},
        {23, "wakeup", "uuu", {5, 700}},          {24, "lock_acquire", "uu", {11}},
        {25, "lock_release", "uu", {11}},         {26, "queue_send", "uuu", {12, 3}},
        {27, "queue_receive", "uuu", {12, 2}},    {28, "dma_submit", "uuuu", {1, 77, 512}},
        {29, "dma_complete", "uuuu", {1, 77, 0}}, {30, "timer_expire", "uu", {4}},
        {31, "state_change", "uuu", {2, 6}},      {32, "deferred_run", "uu", {8}},
    };
    auto r = clio_test::drain(ring);
    ASSERT_EQ(r.size(), want.size());
    for (std::size_t i = 0; i < want.size(); ++i)
    {
        SCOPED_TRACE(want[i].name);
        EXPECT_EQ(r[i].h.k, wire::kind::trace);
        EXPECT_EQ(r[i].h.module, module_id("clio"));
        ASSERT_EQ(r[i].args.size(), want[i].uargs.size() + 1);
        EXPECT_EQ(r[i].u(0), want[i].op);
        for (std::size_t j = 0; j < want[i].uargs.size(); ++j)
        {
            EXPECT_EQ(r[i].args[j + 1].t, wire::tag::uint);
            EXPECT_EQ(r[i].u(j + 1), want[i].uargs[j]);
        }
        EXPECT_EQ(r[i].h.event_id,
                  clio_test::expected_event_id(4, 0, "clio", want[i].name, want[i].sig));
        EXPECT_EQ(hk::event_id(static_cast<std::uint8_t>(want[i].op)), r[i].h.event_id);
        clio_test::dict_entry d;
        ASSERT_TRUE(clio_test::find_dict(r[i].h.event_id, d));
        EXPECT_EQ(d.text, want[i].name);
        EXPECT_EQ(d.signature, want[i].sig);
    }
}

TEST_F(HookTest, TaskCreateCarriesName)
{
    hk::task_create(3, "net_rx", 7);
    hk::task_create(4, nullptr, 1);
    auto r = clio_test::drain(ring);
    ASSERT_EQ(r.size(), 2U);
    EXPECT_EQ(r[0].u(0), 18U);
    EXPECT_EQ(r[0].u(1), 3U);
    EXPECT_EQ(r[0].args[2].t, wire::tag::str);
    EXPECT_EQ(r[0].args[2].b, "net_rx");
    EXPECT_EQ(r[0].u(3), 7U);
    EXPECT_EQ(r[0].h.event_id, clio_test::expected_event_id(4, 0, "clio", "task_create", "uusu"));
    EXPECT_EQ(r[1].args[2].b, "(null)");
}

TEST_F(HookTest, InterruptNestingPerCore)
{
    hk::isr_enter(1);
    hk::isr_enter(2); // nested
    EXPECT_EQ(hk::isr_nesting(0), 2U);
    g_core = 1;
    hk::isr_enter(3);
    EXPECT_EQ(hk::isr_nesting(1), 1U);
    hk::isr_exit(3);
    g_core = 0;
    hk::isr_exit(2);
    hk::isr_exit(1);
    EXPECT_EQ(hk::isr_nesting(0), 0U);
    EXPECT_EQ(hk::isr_nesting(1), 0U);
    EXPECT_EQ(trace::stats().isr_unbalanced, 0U);
    hk::isr_exit(1); // unbalanced: still recorded
    EXPECT_EQ(trace::stats().isr_unbalanced, 1U);
    EXPECT_EQ(hk::isr_nesting(0), 0U);
    g_core = CLIO_TRACE_MAX_CORES;
    hk::isr_enter(1);
    EXPECT_EQ(trace::stats().isr_unbalanced, 2U);
    EXPECT_EQ(clio_test::drain(ring).size(), 8U);
}

TEST_F(HookTest, RuntimeDisabledHooksEmitNothingButTrackNesting)
{
    trace::set_enabled(false);
    hk::task_switch_in(1);
    hk::isr_enter(5);
    EXPECT_EQ(hk::isr_nesting(0), 1U);
    hk::isr_exit(5);
    EXPECT_TRUE(clio_test::drain(ring).empty());
}

TEST_F(HookTest, ResetClearsIsrNesting)
{
    hk::isr_enter(1);
    g_core = 1;
    hk::isr_enter(2);
    EXPECT_EQ(hk::isr_nesting(0), 1U);
    EXPECT_EQ(hk::isr_nesting(1), 1U);
    trace::reset();
    EXPECT_EQ(hk::isr_nesting(0), 0U);
    EXPECT_EQ(hk::isr_nesting(1), 0U);
}
