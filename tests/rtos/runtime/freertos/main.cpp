// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Real FreeRTOS (ARM Cortex-M3 on QEMU mps2-an385) runtime qualification test.
// Links actual FreeRTOS kernel sources with Clio's real clio/adapters/rtos/freertos.hpp
// and exercises mixed-priority tasks, a periodic FreeRTOS software timer, a real NVIC
// hardware-triggered ISR (via NVIC->STIR), a stalled consumer with priority reserve,
// mpsc_ring, logger, trace::hooks, and flight_recorder.

#include "board.hpp"
#include "clio/adapters/rtos/freertos.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/flight_recorder/recorder.hpp"
#include "clio/log/logger.hpp"
#include "clio/trace/hooks.hpp"
#include "clio/trace/tracer.hpp"

#include <FreeRTOS.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <task.h>
#include <timers.h>

namespace
{

constexpr std::uint32_t k_prod_low0 = 0U;
constexpr std::uint32_t k_prod_low1 = 1U;
constexpr std::uint32_t k_prod_high = 2U;
constexpr std::uint32_t k_prod_timer = 3U;
constexpr std::uint32_t k_prod_isr = 4U;
constexpr std::uint32_t k_num_prods = 5U;

constexpr std::uint32_t k_low_ops = 100U;
constexpr std::uint32_t k_high_ops = 60U;
constexpr std::uint32_t k_p2_low_flood = 400U;
constexpr std::uint32_t k_p2_high_burst = 12U;

alignas(8) std::array<std::uint8_t, 16384> g_ring_mem{};
clio::buffer::mpsc_ring g_ring;
clio::clock_source g_clk{};
clio::context_source g_ctx{};
clio::critical_section g_cs{};
clio::log::logger g_logger;

alignas(8) std::array<std::uint8_t, clio::flight_recorder::region_size(8192U)> g_fr_region{};
clio::flight_recorder::recorder g_fr;

// Phase 1 accounting.
std::atomic<std::uint32_t> g_p1_attempted{0U};
std::atomic<std::uint32_t> g_p1_emitted{0U};
std::atomic<std::uint32_t> g_p1_dropped{0U};
std::atomic<std::uint32_t> g_p1_isr_emitted{0U};
std::atomic<std::uint32_t> g_p1_timer_emitted{0U};
std::atomic<std::uint32_t> g_p1_fr_appended{0U};
std::atomic<std::uint32_t> g_p1_done_tasks{0U};
std::atomic<bool> g_p1_timer_active{true};

// Phase 2 (stalled consumer) coordination and accounting.
std::atomic<bool> g_p2_low_go{false};
std::atomic<bool> g_p2_low_done{false};
std::atomic<bool> g_p2_high_go{false};
std::atomic<bool> g_p2_high_done{false};
std::atomic<std::uint32_t> g_p2_low_attempted{0U};
std::atomic<std::uint32_t> g_p2_low_emitted{0U};
std::atomic<std::uint32_t> g_p2_low_dropped{0U};
std::atomic<std::uint32_t> g_p2_high_attempted{0U};
std::atomic<std::uint32_t> g_p2_high_emitted{0U};
std::atomic<std::uint32_t> g_p2_high_dropped{0U};

std::atomic<std::uint32_t> g_isr_seq{0U};
std::atomic<std::uint32_t> g_timer_seq{0U};

// Static FreeRTOS task & timer storage (zero heap).
StaticTask_t g_idle_tcb;
StackType_t g_idle_stack[configMINIMAL_STACK_SIZE];
StaticTask_t g_timer_tcb;
StackType_t g_timer_stack[configTIMER_TASK_STACK_DEPTH];

StaticTask_t g_low0_tcb;
StackType_t g_low0_stack[512];
StaticTask_t g_low1_tcb;
StackType_t g_low1_stack[512];
StaticTask_t g_high_tcb;
StackType_t g_high_stack[512];
StaticTask_t g_consumer_tcb;
StackType_t g_consumer_stack[768];

StaticTimer_t g_periodic_timer_buf;
TimerHandle_t g_periodic_timer = nullptr;

inline std::uint32_t make_id(std::uint32_t prod, std::uint32_t seq) noexcept
{
    return (prod << 16U) | (seq & 0xFFFFU);
}

void low_task_entry(void* param)
{
    const std::uint32_t prod = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(param));
    clio::adapters::freertos::on_task_switched_in();

    for (std::uint32_t seq = 1U; seq <= k_low_ops; ++seq)
    {
        g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st =
            g_logger.emit_text(0U, clio::level::info, make_id(prod, seq), "fr-low");
        if (st == clio::status::ok)
        {
            g_p1_emitted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_p1_dropped.fetch_add(1U, std::memory_order_relaxed);
        }

        if ((seq % 8U) == 0U)
        {
            std::array<std::uint8_t, 16> fr_bytes{};
            fr_bytes[0] = static_cast<std::uint8_t>(prod);
            fr_bytes[1] = static_cast<std::uint8_t>(seq & 0xFFU);
            if (g_fr.append({fr_bytes.data(), fr_bytes.size()}, clio::level::info) ==
                clio::status::ok)
            {
                g_p1_fr_appended.fetch_add(1U, std::memory_order_relaxed);
            }
            clio::adapters::freertos::on_task_switched_out(clio::trace::switch_reason::yielded);
            vTaskDelay(1);
            clio::adapters::freertos::on_task_switched_in();
        }
    }

    g_p1_done_tasks.fetch_add(1U, std::memory_order_release);

    // Phase 2: low0 floods while consumer is stalled.
    if (prod == k_prod_low0)
    {
        while (!g_p2_low_go.load(std::memory_order_acquire))
        {
            vTaskDelay(1);
        }
        for (std::uint32_t seq = 1U; seq <= k_p2_low_flood; ++seq)
        {
            g_p2_low_attempted.fetch_add(1U, std::memory_order_relaxed);
            const clio::status st = g_logger.emit_text(
                0U, clio::level::info, make_id(k_prod_low0, k_low_ops + seq), "fr-p2-low");
            if (st == clio::status::ok)
            {
                g_p2_low_emitted.fetch_add(1U, std::memory_order_relaxed);
            }
            else
            {
                g_p2_low_dropped.fetch_add(1U, std::memory_order_relaxed);
            }
        }
        g_p2_low_done.store(true, std::memory_order_release);
    }

    for (;;)
    {
        vTaskDelay(100);
    }
}

void high_task_entry(void* /*param*/)
{
    clio::adapters::freertos::on_task_switched_in();

    for (std::uint32_t seq = 1U; seq <= k_high_ops; ++seq)
    {
        g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st =
            g_logger.emit_text(0U, clio::level::error, make_id(k_prod_high, seq), "fr-high");
        if (st == clio::status::ok)
        {
            g_p1_emitted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_p1_dropped.fetch_add(1U, std::memory_order_relaxed);
        }

        // Fire real Cortex-M3 NVIC IRQ0 every 2 iterations to preempt task context.
        if ((seq % 2U) == 0U)
        {
            board_trigger_irq0();
        }
        vTaskDelay(1);
    }

    g_p1_done_tasks.fetch_add(1U, std::memory_order_release);

    // Phase 2: emit error records into priority reserve after low0 saturates the ring.
    while (!g_p2_high_go.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }
    for (std::uint32_t seq = 1U; seq <= k_p2_high_burst; ++seq)
    {
        g_p2_high_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st = g_logger.emit_text(
            0U, clio::level::error, make_id(k_prod_high, k_high_ops + seq), "fr-p2-high");
        if (st == clio::status::ok)
        {
            g_p2_high_emitted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_p2_high_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
    }
    g_p2_high_done.store(true, std::memory_order_release);

    for (;;)
    {
        vTaskDelay(100);
    }
}

void periodic_timer_cb(TimerHandle_t /*xTimer*/)
{
    if (!g_p1_timer_active.load(std::memory_order_acquire))
    {
        return;
    }
    const std::uint32_t seq = g_timer_seq.fetch_add(1U, std::memory_order_relaxed) + 1U;
    g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
    const clio::status st =
        g_logger.emit_text(0U, clio::level::warning, make_id(k_prod_timer, seq), "fr-tmr");
    if (st == clio::status::ok)
    {
        g_p1_emitted.fetch_add(1U, std::memory_order_relaxed);
        g_p1_timer_emitted.fetch_add(1U, std::memory_order_relaxed);
    }
    else
    {
        g_p1_dropped.fetch_add(1U, std::memory_order_relaxed);
    }
    clio::trace::hooks::timer_expire(1U);

    std::array<std::uint8_t, 16> fr_bytes{};
    fr_bytes[0] = static_cast<std::uint8_t>(k_prod_timer);
    fr_bytes[1] = static_cast<std::uint8_t>(seq & 0xFFU);
    if (g_fr.append({fr_bytes.data(), fr_bytes.size()}, clio::level::warning) == clio::status::ok)
    {
        g_p1_fr_appended.fetch_add(1U, std::memory_order_relaxed);
    }
}

void consumer_task_entry(void* /*param*/)
{
    std::array<std::uint32_t, k_num_prods> last_seq{};
    std::uint32_t p1_parse_errors = 0U;
    std::uint32_t p1_order_errors = 0U;
    std::uint32_t p1_delivered_log = 0U;
    std::uint32_t p1_delivered_trace = 0U;
    std::uint32_t p1_delivered_isr_flag = 0U;

    auto drain_one = [&](std::uint32_t& log_cnt, std::uint32_t& trace_cnt, std::uint32_t& isr_cnt,
                         std::uint32_t& high_cnt, std::uint32_t& parse_err,
                         std::uint32_t& order_err) -> bool
    {
        auto v = g_ring.peek();
        if (v.data == nullptr)
        {
            return false;
        }
        clio::wire::parsed_record rec{};
        if (clio::wire::parse_record({v.data, v.size}, rec) != clio::status::ok)
        {
            ++parse_err;
        }
        else if (rec.h.k == clio::wire::kind::text || rec.h.k == clio::wire::kind::log)
        {
            ++log_cnt;
            const std::uint32_t prod = rec.h.event_id >> 16U;
            const std::uint32_t seq = rec.h.event_id & 0xFFFFU;
            if (prod >= k_num_prods || seq <= last_seq[prod])
            {
                ++order_err;
            }
            else
            {
                last_seq[prod] = seq;
            }
            if ((rec.h.flags & clio::wire::f_interrupt) != 0U)
            {
                ++isr_cnt;
            }
            if (prod == k_prod_high)
            {
                ++high_cnt;
            }
        }
        else if (rec.h.k == clio::wire::kind::trace)
        {
            ++trace_cnt;
        }
        g_ring.pop();
        return true;
    };

    // Phase 1: drain while mixed-priority tasks + timer + real NVIC IRQ0 run.
    std::uint32_t p1_high_dummy = 0U;
    for (;;)
    {
        if (!drain_one(p1_delivered_log, p1_delivered_trace, p1_delivered_isr_flag, p1_high_dummy,
                       p1_parse_errors, p1_order_errors))
        {
            if (g_p1_done_tasks.load(std::memory_order_acquire) >= 3U)
            {
                g_p1_timer_active.store(false, std::memory_order_release);
                xTimerStop(g_periodic_timer, portMAX_DELAY);
                vTaskDelay(3);
                // Drain remaining records after timer stop.
                while (drain_one(p1_delivered_log, p1_delivered_trace, p1_delivered_isr_flag,
                                 p1_high_dummy, p1_parse_errors, p1_order_errors))
                {
                }
                break;
            }
            vTaskDelay(1);
        }
    }

    // Verify flight_recorder freeze_from_fault and scan integrity.
    g_fr.freeze_from_fault(0xF00DFACEU);
    clio::flight_recorder::region_info fr_info{};
    const bool fr_parsed =
        (clio::flight_recorder::parse_region({g_fr_region.data(), g_fr_region.size()}, fr_info) ==
         clio::status::ok);
    static std::array<clio::flight_recorder::record_ref, 512> fr_refs{};
    clio::flight_recorder::scan_summary fr_summary{};
    const bool fr_scanned =
        fr_parsed && (clio::flight_recorder::scan_records({g_fr_region.data(), g_fr_region.size()},
                                                          fr_info, fr_refs.data(), fr_refs.size(),
                                                          fr_summary) == clio::status::ok);

    // Phase 2: Stalled consumer (priority reserve survival + exact loss accounting).
    // Disable trace during Phase 2 so only Phase 2 log records enter the ring.
    clio::trace::set_enabled(false);
    g_p2_low_go.store(true, std::memory_order_release);
    while (!g_p2_low_done.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }
    g_p2_high_go.store(true, std::memory_order_release);
    while (!g_p2_high_done.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }

    std::uint32_t p2_delivered_log = 0U;
    std::uint32_t p2_delivered_trace = 0U;
    std::uint32_t p2_delivered_isr = 0U;
    std::uint32_t p2_delivered_high = 0U;
    std::uint32_t p2_parse_errors = 0U;
    std::uint32_t p2_order_errors = 0U;
    while (drain_one(p2_delivered_log, p2_delivered_trace, p2_delivered_isr, p2_delivered_high,
                     p2_parse_errors, p2_order_errors))
    {
    }

    const std::uint32_t p1_att = g_p1_attempted.load();
    const std::uint32_t p1_emi = g_p1_emitted.load();
    const std::uint32_t p1_drp = g_p1_dropped.load();
    const std::uint32_t p1_isr = g_p1_isr_emitted.load();
    const std::uint32_t p1_tmr = g_p1_timer_emitted.load();
    const std::uint32_t p1_fr = g_p1_fr_appended.load();

    const std::uint32_t p2_low_att = g_p2_low_attempted.load();
    const std::uint32_t p2_low_emi = g_p2_low_emitted.load();
    const std::uint32_t p2_low_drp = g_p2_low_dropped.load();
    const std::uint32_t p2_high_att = g_p2_high_attempted.load();
    const std::uint32_t p2_high_emi = g_p2_high_emitted.load();
    const std::uint32_t p2_high_drp = g_p2_high_dropped.load();
    const std::uint32_t p2_tot_att = p2_low_att + p2_high_att;
    const std::uint32_t p2_tot_emi = p2_low_emi + p2_high_emi;
    const std::uint32_t p2_tot_drp = p2_low_drp + p2_high_drp;

    console_u32("p1_attempted=", p1_att);
    console_u32("p1_emitted=", p1_emi);
    console_u32("p1_dropped=", p1_drp);
    console_u32("p1_delivered_log=", p1_delivered_log);
    console_u32("p1_delivered_trace=", p1_delivered_trace);
    console_u32("p1_delivered_isr_flag=", p1_delivered_isr_flag);
    console_u32("p1_timer_emitted=", p1_tmr);
    console_u32("p1_fr_records=", static_cast<std::uint32_t>(fr_summary.records));
    console_u32("p2_low_dropped=", p2_low_drp);
    console_u32("p2_high_emitted=", p2_high_emi);
    console_u32("p2_high_delivered=", p2_delivered_high);
    console_u32("p2_delivered_log=", p2_delivered_log);

    bool ok = true;
    auto check = [&](bool cond, const char* msg)
    {
        if (!cond)
        {
            console_puts("FAIL: ");
            console_puts(msg);
            console_puts("\n");
            ok = false;
        }
    };

    check(p1_parse_errors == 0U, "p1_parse_errors == 0");
    check(p1_order_errors == 0U, "p1_order_errors == 0");
    check(p1_att == p1_emi + p1_drp, "p1 attempted == emitted + dropped");
    check(p1_delivered_log == p1_emi, "p1 delivered == emitted");
    check(p1_isr > 0U && p1_delivered_isr_flag == p1_isr, "real NVIC ISR f_interrupt records");
    check(p1_tmr > 0U, "FreeRTOS software timer fired");
    check(p1_delivered_trace > 0U, "trace records delivered");
    check(fr_scanned && fr_summary.corrupt == 0U && fr_summary.records == p1_fr && p1_fr > 0U,
          "flight_recorder integrity");
    check(p2_parse_errors == 0U, "p2_parse_errors == 0");
    check(p2_order_errors == 0U, "p2_order_errors == 0");
    check(p2_low_drp > 0U, "p2 stalled consumer forced low-prio drops");
    check(p2_high_emi == p2_high_att && p2_high_drp == 0U,
          "p2 high-prio priority_reserve survival");
    check(p2_delivered_high == p2_high_emi, "p2 high-prio delivered == emitted");
    check(p2_tot_att == p2_tot_emi + p2_tot_drp, "p2 attempted == emitted + dropped");
    check(p2_delivered_log == p2_tot_emi, "p2 delivered == emitted");
    check(!g_ring.corrupt(), "ring not corrupt");

    if (ok)
    {
        console_puts("FREERTOS RUNTIME PASS\n");
        board_exit(0);
    }
    console_puts("FREERTOS RUNTIME FAIL\n");
    board_exit(1);
}

} // namespace

// Real Cortex-M3 NVIC IRQ0 handler (triggered via NVIC->STIR).
extern "C" void app_irq0_handler()
{
    clio::trace::hooks::isr_enter(0U);
    const std::uint32_t seq = g_isr_seq.fetch_add(1U, std::memory_order_relaxed) + 1U;
    g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
    const clio::status st =
        g_logger.emit_text(0U, clio::level::critical, make_id(k_prod_isr, seq), "fr-isr");
    if (st == clio::status::ok)
    {
        g_p1_emitted.fetch_add(1U, std::memory_order_relaxed);
        g_p1_isr_emitted.fetch_add(1U, std::memory_order_relaxed);
    }
    else
    {
        g_p1_dropped.fetch_add(1U, std::memory_order_relaxed);
    }

    std::array<std::uint8_t, 16> fr_bytes{};
    fr_bytes[0] = static_cast<std::uint8_t>(k_prod_isr);
    fr_bytes[1] = static_cast<std::uint8_t>(seq & 0xFFU);
    if (g_fr.append({fr_bytes.data(), fr_bytes.size()}, clio::level::critical) == clio::status::ok)
    {
        g_p1_fr_appended.fetch_add(1U, std::memory_order_relaxed);
    }
    clio::trace::hooks::isr_exit(0U);
}

extern "C" void vApplicationGetIdleTaskMemory(StaticTask_t** ppxIdleTaskTCBBuffer,
                                              StackType_t** ppxIdleTaskStackBuffer,
                                              uint32_t* pulIdleTaskStackSize)
{
    *ppxIdleTaskTCBBuffer = &g_idle_tcb;
    *ppxIdleTaskStackBuffer = g_idle_stack;
    *pulIdleTaskStackSize = configMINIMAL_STACK_SIZE;
}

extern "C" void vApplicationGetTimerTaskMemory(StaticTask_t** ppxTimerTaskTCBBuffer,
                                               StackType_t** ppxTimerTaskStackBuffer,
                                               uint32_t* pulTimerTaskStackSize)
{
    *ppxTimerTaskTCBBuffer = &g_timer_tcb;
    *ppxTimerTaskStackBuffer = g_timer_stack;
    *pulTimerTaskStackSize = configTIMER_TASK_STACK_DEPTH;
}

extern "C" void vApplicationStackOverflowHook(TaskHandle_t /*xTask*/, char* pcTaskName)
{
    console_puts("FREERTOS STACK OVERFLOW: ");
    console_puts(pcTaskName != nullptr ? pcTaskName : "?");
    console_puts("\n");
    board_exit(21);
}

int main()
{
    board_init();
    console_puts("FREERTOS RUNTIME START\n");

    if (g_ring.init(g_ring_mem.data(), static_cast<std::uint32_t>(g_ring_mem.size()), 2048U) !=
        clio::status::ok)
    {
        console_puts("FAIL: ring.init\n");
        return 2;
    }

    g_clk = clio::adapters::freertos::make_clock_source();
    g_ctx = clio::adapters::freertos::make_context_source();
    g_cs = clio::adapters::freertos::make_critical_section();

    if (g_logger.init(g_ring, &g_clk, &g_ctx) != clio::status::ok)
    {
        console_puts("FAIL: logger.init\n");
        return 3;
    }
    g_logger.set_priority_level(clio::level::error);

    clio::trace::reset();
    clio::trace::install(&g_logger);
    clio::trace::set_context_source(&g_ctx);
    clio::trace::set_enabled(true);

    clio::flight_recorder::config fr_cfg{};
    fr_cfg.overflow = clio::flight_recorder::policy::drop_newest;
    fr_cfg.boot_id = 0xF4EE0001U;
    fr_cfg.nonce = 0x12345678U;
    fr_cfg.cs = &g_cs;
    if (g_fr.format({g_fr_region.data(), g_fr_region.size()}, fr_cfg) != clio::status::ok)
    {
        console_puts("FAIL: flight_recorder.format\n");
        return 4;
    }

    xTaskCreateStatic(low_task_entry, "low0",
                      static_cast<std::uint32_t>(sizeof(g_low0_stack) / sizeof(StackType_t)),
                      reinterpret_cast<void*>(static_cast<std::uintptr_t>(k_prod_low0)), 1,
                      g_low0_stack, &g_low0_tcb);
    xTaskCreateStatic(low_task_entry, "low1",
                      static_cast<std::uint32_t>(sizeof(g_low1_stack) / sizeof(StackType_t)),
                      reinterpret_cast<void*>(static_cast<std::uintptr_t>(k_prod_low1)), 1,
                      g_low1_stack, &g_low1_tcb);
    xTaskCreateStatic(high_task_entry, "high",
                      static_cast<std::uint32_t>(sizeof(g_high_stack) / sizeof(StackType_t)),
                      nullptr, 3, g_high_stack, &g_high_tcb);
    xTaskCreateStatic(consumer_task_entry, "cons",
                      static_cast<std::uint32_t>(sizeof(g_consumer_stack) / sizeof(StackType_t)),
                      nullptr, 2, g_consumer_stack, &g_consumer_tcb);

    g_periodic_timer = xTimerCreateStatic("tmr", pdMS_TO_TICKS(2), pdTRUE, nullptr,
                                          periodic_timer_cb, &g_periodic_timer_buf);
    xTimerStart(g_periodic_timer, 0);

    vTaskStartScheduler();
    console_puts("FAIL: scheduler returned\n");
    return 5;
}
