// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Compile-check and functional verification of the FreeRTOS, Zephyr, and ThreadX RTOS adapters
// against minimal mock RTOS API shims.

#include "clio/adapters/rtos/freertos.hpp"
#include "clio/adapters/rtos/threadx.hpp"
#include "clio/adapters/rtos/zephyr.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/log/logger.hpp"
#include "clio/trace/hooks.hpp"
#include "clio/trace/tracer.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace
{

struct trace_guard
{
    trace_guard()
    {
        clio::trace::reset();
        clio::trace::set_enabled(true);
    }
    ~trace_guard()
    {
        clio::trace::set_enabled(false);
        clio::trace::install(nullptr);
        clio::trace::set_context_source(nullptr);
        clio::trace::set_id_lock(nullptr);
        clio::log::install(nullptr);
    }
};

} // namespace

TEST(RtosAdapters, FreeRtosWiringAndHooks)
{
    trace_guard guard;

    alignas(8) std::array<std::uint8_t, 4096> mem{};
    clio::buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem.data(), static_cast<std::uint32_t>(mem.size())), clio::status::ok);

    const clio::context_source ctx = clio::adapters::freertos::make_context_source();
    const clio::clock_source clk = clio::adapters::freertos::make_clock_source(1U);
    const clio::critical_section cs = clio::adapters::freertos::make_critical_section();

    clio::log::logger log;
    ASSERT_EQ(log.init(ring, &clk, &ctx), clio::status::ok);
    clio::trace::install(&log);
    clio::trace::set_context_source(&ctx);
    clio::trace::set_id_lock(&cs);

    int dummy_task_a = 0;
    int dummy_task_b = 0;
    clio_mock_freertos::tls_current_task = &dummy_task_a;
    clio_mock_freertos::tls_in_isr = pdFALSE;
    clio_mock_freertos::global_state().ticks.store(1234U, std::memory_order_relaxed);

    EXPECT_EQ(ctx.context_id(ctx.ctx),
              clio::adapters::freertos::task_id_from_handle(&dummy_task_a));
    EXPECT_FALSE(ctx.in_interrupt(ctx.ctx));
    EXPECT_EQ(clk.now(), 1234U);
    EXPECT_EQ(clk.domain.id, 1U);
    EXPECT_EQ(clk.domain.frequency_hz, configTICK_RATE_HZ);

    // Task-context critical section.
    const auto entries_before = clio_mock_freertos::global_state().critical_entries.load();
    const auto exits_before = clio_mock_freertos::global_state().critical_exits.load();
    const std::uint32_t saved = cs.enter(cs.ctx);
    cs.exit(cs.ctx, saved);
    EXPECT_EQ(clio_mock_freertos::global_state().critical_entries.load(), entries_before + 1U);
    EXPECT_EQ(clio_mock_freertos::global_state().critical_exits.load(), exits_before + 1U);

    // Emit a task-context log and trace hooks.
    ASSERT_EQ(log.emit_text(0, clio::level::info, 0x10U, "task-msg"), clio::status::ok);
    CLIO_FREERTOS_TRACE_TASK_CREATE(&dummy_task_b, "worker", 3U);
    CLIO_FREERTOS_TRACE_TASK_SWITCHED_OUT();
    clio_mock_freertos::tls_current_task = &dummy_task_b;
    CLIO_FREERTOS_TRACE_TASK_SWITCHED_IN();

    // ISR-context critical section and log emission.
    clio_mock_freertos::tls_in_isr = pdTRUE;
    clio_mock_freertos::global_state().ticks.store(1235U, std::memory_order_relaxed);
    EXPECT_TRUE(ctx.in_interrupt(ctx.ctx));
    const auto isr_entries_before = clio_mock_freertos::global_state().isr_critical_entries.load();
    const auto isr_exits_before = clio_mock_freertos::global_state().isr_critical_exits.load();
    const std::uint32_t isr_saved = cs.enter(cs.ctx);
    cs.exit(cs.ctx, isr_saved);
    EXPECT_EQ(clio_mock_freertos::global_state().isr_critical_entries.load(),
              isr_entries_before + 1U);
    EXPECT_EQ(clio_mock_freertos::global_state().isr_critical_exits.load(), isr_exits_before + 1U);

    ASSERT_EQ(log.emit_text(0, clio::level::error, 0x11U, "isr-msg"), clio::status::ok);
    clio_mock_freertos::tls_in_isr = pdFALSE;
    CLIO_FREERTOS_TRACE_TASK_DELETE(&dummy_task_b);

    // Drain and verify wire records carry expected timestamps, context ids, and interrupt flag.
    std::size_t count = 0;
    std::size_t isr_flagged = 0;
    std::size_t trace_records = 0;
    for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
    {
        clio::wire::parsed_record rec{};
        ASSERT_EQ(clio::wire::parse_record({v.data, v.size}, rec), clio::status::ok);
        EXPECT_NE(rec.h.flags & clio::wire::f_timestamp, 0U);
        EXPECT_NE(rec.h.flags & clio::wire::f_context, 0U);
        if ((rec.h.flags & clio::wire::f_interrupt) != 0U)
        {
            ++isr_flagged;
            EXPECT_EQ(rec.opt.timestamp, 1235U);
        }
        if (rec.h.k == clio::wire::kind::trace)
        {
            ++trace_records;
        }
        ++count;
        ring.pop();
    }
    EXPECT_EQ(count, 6U);
    EXPECT_EQ(isr_flagged, 1U);
    EXPECT_EQ(trace_records, 4U);
    EXPECT_FALSE(ring.corrupt());
}

TEST(RtosAdapters, ZephyrWiringAndHooks)
{
    trace_guard guard;

    alignas(8) std::array<std::uint8_t, 4096> mem{};
    clio::buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem.data(), static_cast<std::uint32_t>(mem.size())), clio::status::ok);

    const clio::context_source ctx = clio::adapters::zephyr::make_context_source();
    const clio::clock_source clk = clio::adapters::zephyr::make_clock_source(2U);
    const clio::critical_section cs = clio::adapters::zephyr::make_critical_section();

    clio::log::logger log;
    ASSERT_EQ(log.init(ring, &clk, &ctx), clio::status::ok);
    clio::trace::install(&log);
    clio::trace::set_context_source(&ctx);
    clio::trace::set_id_lock(&cs);

    k_thread thread_a{1U};
    clio_mock_zephyr::tls_current_thread = &thread_a;
    clio_mock_zephyr::tls_in_isr = false;
    clio_mock_zephyr::global_state().uptime_ticks.store(5000, std::memory_order_relaxed);

    EXPECT_EQ(ctx.context_id(ctx.ctx), clio::adapters::zephyr::thread_id_from_tid(&thread_a));
    EXPECT_FALSE(ctx.in_interrupt(ctx.ctx));
    EXPECT_EQ(clk.now(), 5000U);
    EXPECT_EQ(clk.domain.id, 2U);
    EXPECT_EQ(clk.domain.frequency_hz, CONFIG_SYS_CLOCK_TICKS_PER_SEC);

    const auto locks_before = clio_mock_zephyr::global_state().irq_locks.load();
    const auto unlocks_before = clio_mock_zephyr::global_state().irq_unlocks.load();
    const std::uint32_t key = cs.enter(cs.ctx);
    cs.exit(cs.ctx, key);
    EXPECT_EQ(clio_mock_zephyr::global_state().irq_locks.load(), locks_before + 1U);
    EXPECT_EQ(clio_mock_zephyr::global_state().irq_unlocks.load(), unlocks_before + 1U);

    clio::adapters::zephyr::on_thread_create(&thread_a, "zephyr-main", 5);
    CLIO_ZEPHYR_SYS_TRACE_THREAD_SWITCHED_IN();
    clio_mock_zephyr::tls_in_isr = true;
    CLIO_ZEPHYR_SYS_TRACE_ISR_ENTER(14U);
    EXPECT_EQ(clio::trace::hooks::isr_nesting(0U), 1U);
    ASSERT_EQ(log.emit_text(0, clio::level::warning, 0x20U, "zephyr-isr"), clio::status::ok);
    CLIO_ZEPHYR_SYS_TRACE_ISR_EXIT(14U);
    EXPECT_EQ(clio::trace::hooks::isr_nesting(0U), 0U);
    clio_mock_zephyr::tls_in_isr = false;
    CLIO_ZEPHYR_SYS_TRACE_THREAD_SWITCHED_OUT();
    clio::adapters::zephyr::on_thread_abort(&thread_a);

    std::size_t count = 0;
    for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
    {
        clio::wire::parsed_record rec{};
        ASSERT_EQ(clio::wire::parse_record({v.data, v.size}, rec), clio::status::ok);
        ++count;
        ring.pop();
    }
    EXPECT_EQ(count, 7U);
    EXPECT_EQ(clio::trace::stats().isr_unbalanced, 0U);
}

TEST(RtosAdapters, ThreadXWiringAndHooks)
{
    trace_guard guard;

    alignas(8) std::array<std::uint8_t, 4096> mem{};
    clio::buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem.data(), static_cast<std::uint32_t>(mem.size())), clio::status::ok);

    bool simulated_isr = false;
    auto isr_query = [](void* p) noexcept -> bool { return *static_cast<const bool*>(p); };

    const clio::context_source ctx =
        clio::adapters::threadx::make_context_source(isr_query, &simulated_isr);
    const clio::clock_source clk = clio::adapters::threadx::make_clock_source(100U, 3U);
    const clio::critical_section cs = clio::adapters::threadx::make_critical_section();

    clio::log::logger log;
    ASSERT_EQ(log.init(ring, &clk, &ctx), clio::status::ok);
    clio::trace::install(&log);
    clio::trace::set_context_source(&ctx);
    clio::trace::set_id_lock(&cs);

    TX_THREAD thread_x{42U};
    clio_mock_threadx::tls_current_thread = &thread_x;
    clio_mock_threadx::global_state().time_ticks.store(900U, std::memory_order_relaxed);

    EXPECT_EQ(ctx.context_id(ctx.ctx), clio::adapters::threadx::thread_id_from_ptr(&thread_x));
    EXPECT_FALSE(ctx.in_interrupt(ctx.ctx));
    EXPECT_EQ(clk.now(), 900U);
    EXPECT_EQ(clk.domain.id, 3U);
    EXPECT_EQ(clk.domain.frequency_hz, 100U);

    const auto disables_before = clio_mock_threadx::global_state().int_disables.load();
    const auto restores_before = clio_mock_threadx::global_state().int_restores.load();
    const std::uint32_t posture = cs.enter(cs.ctx);
    cs.exit(cs.ctx, posture);
    EXPECT_EQ(clio_mock_threadx::global_state().int_disables.load(), disables_before + 1U);
    EXPECT_EQ(clio_mock_threadx::global_state().int_restores.load(), restores_before + 1U);

    CLIO_THREADX_EXECUTION_THREAD_ENTER(&thread_x);
    simulated_isr = true;
    CLIO_THREADX_EXECUTION_ISR_ENTER(7U);
    ASSERT_EQ(log.emit_text(0, clio::level::critical, 0x30U, "tx-isr"), clio::status::ok);
    CLIO_THREADX_EXECUTION_ISR_EXIT(7U);
    simulated_isr = false;
    CLIO_THREADX_EXECUTION_THREAD_EXIT(&thread_x);

    std::size_t count = 0;
    std::size_t isr_count = 0;
    for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
    {
        clio::wire::parsed_record rec{};
        ASSERT_EQ(clio::wire::parse_record({v.data, v.size}, rec), clio::status::ok);
        if ((rec.h.flags & clio::wire::f_interrupt) != 0U)
        {
            ++isr_count;
        }
        ++count;
        ring.pop();
    }
    EXPECT_EQ(count, 5U);
    EXPECT_EQ(isr_count, 3U); // isr_enter + tx-isr + isr_exit
    EXPECT_EQ(clio::trace::stats().isr_unbalanced, 0U);
}
