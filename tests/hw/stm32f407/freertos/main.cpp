// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Real FreeRTOS (ARM Cortex-M4F) physical hardware qualification firmware for
// FK407M2-ZGT6 (STM32F407ZGT6 @ 168 MHz).
//
// Exercises static-only FreeRTOS tasks (zero heap), real nested hardware timer
// ISRs (TIM2 prio 7 @ 1500 Hz preempted by TIM3 prio 6 @ 3500 Hz), Clio's
// lock-free mpsc_ring + clio::adapters::freertos, reservation/abort cycles,
// priority-reserve survival under saturation, and DMA2 Stream 7 binary framing
// via clio::sinks::stream_sink.

#include "clio/adapters/rtos/freertos.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/log/logger.hpp"
#include "clio/sinks/stream_sink.hpp"
#include "stm32f407_bsp.hpp"

#include <FreeRTOS.h>

#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <task.h>

namespace
{

using namespace clio::hw::f407;

constexpr std::uint64_t k_sentinel_word = 0xCAFEBABEDEADBEEFULL;
constexpr std::size_t k_sentinel_words = 8U;

struct alignas(8) guarded_storage
{
    std::uint64_t head_guard[k_sentinel_words];
    std::uint8_t ring_buf[8192];
    std::uint64_t mid_guard[k_sentinel_words];
    std::uint8_t staging_buf[2048];
    std::uint64_t tail_guard[k_sentinel_words];
    std::uint8_t dma_bounce[256];
    std::uint64_t end_guard[k_sentinel_words];
};

guarded_storage g_mem{};

void init_sentinels() noexcept
{
    for (std::size_t i = 0U; i < k_sentinel_words; ++i)
    {
        g_mem.head_guard[i] = k_sentinel_word;
        g_mem.mid_guard[i] = k_sentinel_word;
        g_mem.tail_guard[i] = k_sentinel_word;
        g_mem.end_guard[i] = k_sentinel_word;
    }
}

[[nodiscard]] bool check_sentinels() noexcept
{
    for (std::size_t i = 0U; i < k_sentinel_words; ++i)
    {
        if (g_mem.head_guard[i] != k_sentinel_word || g_mem.mid_guard[i] != k_sentinel_word ||
            g_mem.tail_guard[i] != k_sentinel_word || g_mem.end_guard[i] != k_sentinel_word)
        {
            return false;
        }
    }
    return true;
}

// Structured call sites for Clio logger::emit().
constexpr clio::detail::site k_site_high{
    0x1001U, 1U, static_cast<std::uint8_t>(clio::level::critical), clio::wire::kind::log};
constexpr clio::detail::site k_site_norm{0x1002U, 2U, static_cast<std::uint8_t>(clio::level::info),
                                         clio::wire::kind::log};
constexpr clio::detail::site k_site_low{0x1003U, 3U, static_cast<std::uint8_t>(clio::level::debug),
                                        clio::wire::kind::log};
constexpr clio::detail::site k_site_tim2{0x2002U, 4U, static_cast<std::uint8_t>(clio::level::info),
                                         clio::wire::kind::log};
constexpr clio::detail::site k_site_tim3{
    0x2003U, 5U, static_cast<std::uint8_t>(clio::level::warning), clio::wire::kind::log};
constexpr clio::detail::site k_site_bin{0x4000U, 6U, static_cast<std::uint8_t>(clio::level::info),
                                        clio::wire::kind::log};
constexpr clio::detail::site k_site_bench{0x5001U, 7U, static_cast<std::uint8_t>(clio::level::info),
                                          clio::wire::kind::log};

// Global caller-owned Clio instances (zero dynamic allocation).
clio::buffer::mpsc_ring g_ring;
clio::clock_source g_clk{};
clio::context_source g_ctx{};
clio::log::logger g_logger;
clio::sinks::stream_sink g_stream_sink;

// DMA2 Stream 7 transport adapter for clio::sinks::stream_sink.
struct dma_transport_ctx
{
    clio::sinks::stream_sink* sink = nullptr;
    std::uint64_t dma_bytes = 0U;
    std::uint32_t dma_transfers = 0U;
};

dma_transport_ctx g_dma_ctx{};

void dma_tc_trampoline(void* ctx) noexcept
{
    auto* c = static_cast<dma_transport_ctx*>(ctx);
    if (c != nullptr && c->sink != nullptr)
    {
        c->sink->notify_writable();
    }
}

std::size_t dma_write_cb(void* ctx, const std::uint8_t* data, std::size_t len) noexcept
{
    auto* c = static_cast<dma_transport_ctx*>(ctx);
    if (c == nullptr || usart1_dma_busy())
    {
        return 0U;
    }
    const std::size_t n = (len > sizeof(g_mem.dma_bounce)) ? sizeof(g_mem.dma_bounce) : len;
    std::memcpy(g_mem.dma_bounce, data, n);
    if (!usart1_dma_start(g_mem.dma_bounce, static_cast<std::uint16_t>(n)))
    {
        return 0U;
    }
    c->dma_bytes += n;
    ++c->dma_transfers;
    return n;
}

bool dma_ready_cb(void* ctx) noexcept
{
    return (ctx != nullptr) && !usart1_dma_busy();
}

// Phase coordination flags.
std::atomic<bool> g_phase1_go{false};
std::atomic<std::uint32_t> g_phase1_done{0U};
std::atomic<bool> g_phase2_low_go{false};
std::atomic<bool> g_phase2_low_done{false};
std::atomic<bool> g_phase2_high_go{false};
std::atomic<bool> g_phase2_high_done{false};

// Task accounting.
std::atomic<std::uint32_t> g_task_attempted{0U};
std::atomic<std::uint32_t> g_task_accepted{0U};
std::atomic<std::uint32_t> g_task_dropped{0U};
std::atomic<std::uint32_t> g_high_attempted{0U};
std::atomic<std::uint32_t> g_high_accepted{0U};
std::atomic<std::uint32_t> g_high_dropped{0U};
std::atomic<std::uint32_t> g_p2_low_dropped{0U};
std::atomic<std::uint32_t> g_aborts_verified{0U};
std::atomic<std::uint32_t> g_abort_errors{0U};

// Nested hardware ISR state (TIM2 prio 7 @ 1500 Hz, TIM3 prio 6 @ 3500 Hz).
std::atomic<bool> g_isr_enable{false};
std::atomic<bool> g_tim2_in_isr{false};
std::atomic<std::uint32_t> g_tim2_count{0U};
std::atomic<std::uint32_t> g_tim3_count{0U};
std::atomic<std::uint32_t> g_nested_count{0U};
std::atomic<std::uint32_t> g_isr_accepted{0U};
std::atomic<std::uint32_t> g_isr_dropped{0U};
std::atomic<std::uint32_t> g_isr_max_cyc{0U};
std::atomic<std::uint64_t> g_isr_sum_cyc{0U};

void update_max(std::atomic<std::uint32_t>& dst, std::uint32_t val) noexcept
{
    std::uint32_t cur = dst.load(std::memory_order_relaxed);
    while (val > cur && !dst.compare_exchange_weak(cur, val, std::memory_order_relaxed))
    {
    }
}

void tim2_isr_handler() noexcept
{
    if (!g_isr_enable.load(std::memory_order_relaxed))
    {
        return;
    }
    g_tim2_in_isr.store(true, std::memory_order_relaxed);
    const std::uint32_t seq = g_tim2_count.fetch_add(1U, std::memory_order_relaxed);

    const std::uint32_t t0 = dwt_cycles();
    const clio::status st = g_logger.emit(k_site_tim2, seq, 2U);
    const std::uint32_t dt = dwt_cycles() - t0;

    if (st == clio::status::ok)
    {
        g_isr_accepted.fetch_add(1U, std::memory_order_relaxed);
    }
    else
    {
        g_isr_dropped.fetch_add(1U, std::memory_order_relaxed);
    }
    g_isr_sum_cyc.fetch_add(dt, std::memory_order_relaxed);
    update_max(g_isr_max_cyc, dt);

    // ~6 us window so higher-priority TIM3 (prio 6) reliably preempts TIM2 (prio 7).
    const std::uint32_t spin_start = dwt_cycles();
    while ((dwt_cycles() - spin_start) < 1008U)
    {
    }
    g_tim2_in_isr.store(false, std::memory_order_relaxed);
}

void tim3_isr_handler() noexcept
{
    if (!g_isr_enable.load(std::memory_order_relaxed))
    {
        return;
    }
    if (g_tim2_in_isr.load(std::memory_order_relaxed))
    {
        g_nested_count.fetch_add(1U, std::memory_order_relaxed);
    }
    const std::uint32_t seq = g_tim3_count.fetch_add(1U, std::memory_order_relaxed);

    const std::uint32_t t0 = dwt_cycles();
    const clio::status st = g_logger.emit(k_site_tim3, seq, 3U);
    const std::uint32_t dt = dwt_cycles() - t0;

    if (st == clio::status::ok)
    {
        g_isr_accepted.fetch_add(1U, std::memory_order_relaxed);
    }
    else
    {
        g_isr_dropped.fetch_add(1U, std::memory_order_relaxed);
    }
    g_isr_sum_cyc.fetch_add(dt, std::memory_order_relaxed);
    update_max(g_isr_max_cyc, dt);
}

// Static FreeRTOS task storage (zero heap).
constexpr std::uint32_t k_prod_stack_words = 512U;
constexpr std::uint32_t k_cons_stack_words = 768U;

StaticTask_t g_idle_tcb;
StackType_t g_idle_stack[configMINIMAL_STACK_SIZE];

StaticTask_t g_high_tcb;
StackType_t g_high_stack[k_prod_stack_words];
TaskHandle_t g_high_handle = nullptr;

StaticTask_t g_norm_tcb;
StackType_t g_norm_stack[k_prod_stack_words];
TaskHandle_t g_norm_handle = nullptr;

StaticTask_t g_low_tcb;
StackType_t g_low_stack[k_prod_stack_words];
TaskHandle_t g_low_handle = nullptr;

StaticTask_t g_cons_tcb;
StackType_t g_cons_stack[k_cons_stack_words];
TaskHandle_t g_cons_handle = nullptr;

// High-priority producer (prio 3): emits critical/high-prio records.
void high_prod_task(void* /*param*/)
{
    while (!g_phase1_go.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }

    // Phase 1: 120 critical records spaced by 1 ms (~120 ms window for nested TIM2/TIM3 ISRs).
    for (std::uint32_t i = 0U; i < 120U; ++i)
    {
        g_task_attempted.fetch_add(1U, std::memory_order_relaxed);
        g_high_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_high, i, 0xA000U + i) == clio::status::ok)
        {
            g_task_accepted.fetch_add(1U, std::memory_order_relaxed);
            g_high_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_task_dropped.fetch_add(1U, std::memory_order_relaxed);
            g_high_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
        vTaskDelay(1);
    }
    g_phase1_done.fetch_add(1U, std::memory_order_release);

    // Phase 2: emit critical burst into priority reserve after low_prod saturates the ring.
    while (!g_phase2_high_go.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }
    for (std::uint32_t i = 0U; i < 16U; ++i)
    {
        g_task_attempted.fetch_add(1U, std::memory_order_relaxed);
        g_high_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_high, 1000U + i, 0xB000U + i) == clio::status::ok)
        {
            g_task_accepted.fetch_add(1U, std::memory_order_relaxed);
            g_high_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_task_dropped.fetch_add(1U, std::memory_order_relaxed);
            g_high_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
    }
    g_phase2_high_done.store(true, std::memory_order_release);

    for (;;)
    {
        vTaskDelay(100);
    }
}

// Normal-priority producer (prio 2): structured records + reservation/abort cycles.
void norm_prod_task(void* /*param*/)
{
    while (!g_phase1_go.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }

    for (std::uint32_t i = 0U; i < 320U; ++i)
    {
        g_task_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_norm, i, i * 3U) == clio::status::ok)
        {
            g_task_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_task_dropped.fetch_add(1U, std::memory_order_relaxed);
        }

        if ((i & 15U) == 0U)
        {
            auto res = g_ring.reserve(24U);
            if (res)
            {
                const clio::status st_abort = g_ring.abort(res);
                const clio::status st_double = g_ring.abort(res);
                const clio::status st_commit = g_ring.commit(res);
                if (st_abort == clio::status::ok && st_double != clio::status::ok &&
                    st_commit != clio::status::ok)
                {
                    g_aborts_verified.fetch_add(1U, std::memory_order_relaxed);
                }
                else
                {
                    g_abort_errors.fetch_add(1U, std::memory_order_relaxed);
                }
            }
            vTaskDelay(1);
        }
    }
    g_phase1_done.fetch_add(1U, std::memory_order_release);

    for (;;)
    {
        vTaskDelay(100);
    }
}

// Low-priority producer (prio 1): steady load in Phase 1 + deliberate saturation in Phase 2.
void low_prod_task(void* /*param*/)
{
    while (!g_phase1_go.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }

    for (std::uint32_t i = 0U; i < 320U; ++i)
    {
        g_task_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_low, i, i ^ 0x55AAU) == clio::status::ok)
        {
            g_task_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_task_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
        if ((i & 15U) == 15U)
        {
            vTaskDelay(1);
        }
    }
    g_phase1_done.fetch_add(1U, std::memory_order_release);

    // Phase 2: flood ring while consumer is paused to force controlled drops.
    while (!g_phase2_low_go.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }
    for (std::uint32_t i = 0U; i < 400U; ++i)
    {
        g_task_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_low, 2000U + i, i) == clio::status::ok)
        {
            g_task_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_task_dropped.fetch_add(1U, std::memory_order_relaxed);
            g_p2_low_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
    }
    g_phase2_low_done.store(true, std::memory_order_release);

    for (;;)
    {
        vTaskDelay(100);
    }
}

struct drain_stats
{
    std::uint64_t delivered = 0U;
    std::uint64_t bad_records = 0U;
    std::uint64_t high_prio_delivered = 0U;
    std::uint64_t isr_flag_delivered = 0U;
    std::uint64_t bin_frames_sent = 0U;
};

std::uint32_t drain_ring(drain_stats& out, bool forward_to_dma_sink) noexcept
{
    std::uint32_t drained = 0U;
    for (;;)
    {
        const clio::buffer::record_view v = g_ring.peek();
        if (v.data == nullptr)
        {
            break;
        }
        clio::wire::parsed_record parsed{};
        if (clio::wire::parse_record(clio::bytes_view{v.data, v.size}, parsed) != clio::status::ok)
        {
            ++out.bad_records;
        }
        else
        {
            ++out.delivered;
            if (parsed.h.lvl >= static_cast<std::uint8_t>(clio::level::critical))
            {
                ++out.high_prio_delivered;
            }
            if ((parsed.h.flags & clio::wire::f_interrupt) != 0U)
            {
                ++out.isr_flag_delivered;
            }
            if (forward_to_dma_sink)
            {
                while (g_stream_sink.consume(parsed, clio::bytes_view{v.data, v.size}) ==
                       clio::status::no_space)
                {
                    (void)g_stream_sink.poll();
                }
                (void)g_stream_sink.poll();
                ++out.bin_frames_sent;
            }
        }
        g_ring.pop();
        ++drained;
    }
    if (forward_to_dma_sink)
    {
        while (g_stream_sink.staged_bytes() > 0U)
        {
            (void)g_stream_sink.poll();
        }
    }
    return drained;
}

void run_dwt_perf_benchmark(std::uint32_t isr_avg_cyc, std::uint32_t isr_max_cyc) noexcept
{
    constexpr std::uint32_t k_iters = 1000U;
    std::uint32_t min_cyc = ~0U;
    std::uint32_t max_cyc = 0U;
    std::uint64_t sum_cyc = 0U;

    for (std::uint32_t i = 0U; i < k_iters; ++i)
    {
        const std::uint32_t t0 = dwt_cycles();
        const clio::status st = g_logger.emit(k_site_bench, i, i ^ 0x55AAU);
        const std::uint32_t dt = dwt_cycles() - t0;
        if (st == clio::status::ok)
        {
            if (dt < min_cyc)
            {
                min_cyc = dt;
            }
            if (dt > max_cyc)
            {
                max_cyc = dt;
            }
            sum_cyc += dt;
        }
        if ((i & 31U) == 31U)
        {
            while (g_ring.peek().data != nullptr)
            {
                g_ring.pop();
            }
        }
    }
    while (g_ring.peek().data != nullptr)
    {
        g_ring.pop();
    }

    // Fill normal area and measure bounded overload drop-path latency.
    while (g_logger.emit(k_site_low, 0U, 0U) == clio::status::ok)
    {
    }
    std::uint32_t ov_max = 0U;
    std::uint64_t ov_sum = 0U;
    constexpr std::uint32_t k_ov_iters = 200U;
    for (std::uint32_t i = 0U; i < k_ov_iters; ++i)
    {
        const std::uint32_t t0 = dwt_cycles();
        (void)g_logger.emit(k_site_low, i, 0U);
        const std::uint32_t dt = dwt_cycles() - t0;
        if (dt > ov_max)
        {
            ov_max = dt;
        }
        ov_sum += dt;
    }
    while (g_ring.peek().data != nullptr)
    {
        g_ring.pop();
    }

    const std::uint32_t avg_cyc = static_cast<std::uint32_t>(sum_cyc / k_iters);
    const std::uint32_t ov_avg = static_cast<std::uint32_t>(ov_sum / k_ov_iters);
    usart1_printf(
        "CLIO_HW_PERF clio_min_cyc=%" PRIu32 " clio_avg_cyc=%" PRIu32 " clio_max_cyc=%" PRIu32
        " clio_avg_ns=%" PRIu64 " isr_avg_cyc=%" PRIu32 " isr_max_cyc=%" PRIu32
        " overload_avg_cyc=%" PRIu32 " overload_max_cyc=%" PRIu32 "\n",
        min_cyc, avg_cyc, max_cyc, cycles_to_ns(avg_cyc), isr_avg_cyc, isr_max_cyc, ov_avg, ov_max);
}

// Consumer & orchestrator task (prio 2).
void consumer_task(void* /*param*/)
{
    drain_stats stats{};
    std::uint32_t failures = 0U;

    // Phase 1: Start nested hardware timer ISRs (TIM2 prio 7 @ 1500 Hz, TIM3 prio 6 @ 3500 Hz).
    g_isr_enable.store(true, std::memory_order_release);
    tim2_start(1500U, 7U, tim2_isr_handler);
    tim3_start(3500U, 6U, tim3_isr_handler);
    g_phase1_go.store(true, std::memory_order_release);

    for (;;)
    {
        const std::uint32_t n = drain_ring(stats, false);
        if (n == 0U)
        {
            if (g_phase1_done.load(std::memory_order_acquire) >= 3U)
            {
                break;
            }
            vTaskDelay(1);
        }
    }

    // Stop nested hardware timer ISRs cleanly and drain all Phase 1 records.
    g_isr_enable.store(false, std::memory_order_release);
    tim2_stop();
    tim3_stop();
    vTaskDelay(2);
    (void)drain_ring(stats, false);

    // Phase 2: Stalled consumer saturation + high-priority reserve survival.
    g_phase2_low_go.store(true, std::memory_order_release);
    while (!g_phase2_low_done.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }
    g_phase2_high_go.store(true, std::memory_order_release);
    while (!g_phase2_high_done.load(std::memory_order_acquire))
    {
        vTaskDelay(1);
    }
    (void)drain_ring(stats, false);

    // Phase 3: Final binary batch (>= 64 records) via clio::sinks::stream_sink + DMA2 Stream 7.
    constexpr std::uint32_t k_bin_records = 96U;
    usart1_puts("CLIO_BIN_BEGIN\n");
    const std::uint32_t dma_t0 = dwt_cycles();
    for (std::uint32_t i = 0U; i < k_bin_records; ++i)
    {
        g_task_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_bin, i, 0xF4070000U + i) == clio::status::ok)
        {
            g_task_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_task_dropped.fetch_add(1U, std::memory_order_relaxed);
            ++failures;
        }
    }
    (void)drain_ring(stats, true);
    usart1_dma_wait_idle();
    const std::uint32_t dma_cyc = dwt_cycles() - dma_t0;
    usart1_puts("\nCLIO_BIN_END\n");

    // Snapshot exact Phase 1-3 accounting before isolated DWT micro-benchmark.
    const std::uint64_t task_att = g_task_attempted.load(std::memory_order_relaxed);
    const std::uint64_t task_acc = g_task_accepted.load(std::memory_order_relaxed);
    const std::uint64_t task_drp = g_task_dropped.load(std::memory_order_relaxed);
    const std::uint64_t isr_acc = g_isr_accepted.load(std::memory_order_relaxed);
    const std::uint64_t isr_drp = g_isr_dropped.load(std::memory_order_relaxed);
    const std::uint64_t isr_tot = isr_acc + isr_drp;
    const std::uint64_t tot_att = task_att + isr_tot;
    const std::uint64_t tot_acc = task_acc + isr_acc;
    const std::uint64_t tot_drp = task_drp + isr_drp;

    const std::uint32_t hp_att = g_high_attempted.load(std::memory_order_relaxed);
    const std::uint32_t hp_acc = g_high_accepted.load(std::memory_order_relaxed);
    const std::uint32_t hp_drp = g_high_dropped.load(std::memory_order_relaxed);
    const std::uint32_t p2_low_drp = g_p2_low_dropped.load(std::memory_order_relaxed);
    const std::uint32_t aborted = g_aborts_verified.load(std::memory_order_relaxed);
    const std::uint32_t abort_err = g_abort_errors.load(std::memory_order_relaxed);
    const std::uint32_t tim2_cnt = g_tim2_count.load(std::memory_order_relaxed);
    const std::uint32_t tim3_cnt = g_tim3_count.load(std::memory_order_relaxed);
    const std::uint32_t nested_cnt = g_nested_count.load(std::memory_order_relaxed);
    const std::uint32_t isr_avg_cyc =
        (isr_tot > 0U) ? static_cast<std::uint32_t>(g_isr_sum_cyc.load() / isr_tot) : 0U;
    const std::uint32_t isr_max_cyc = g_isr_max_cyc.load(std::memory_order_relaxed);
    const std::uint64_t dma_bps =
        (dma_cyc > 0U) ? (g_dma_ctx.dma_bytes * k_sysclk_hz) / dma_cyc : 0U;

    // Phase 4: Isolated DWT latency benchmark.
    run_dwt_perf_benchmark(isr_avg_cyc, isr_max_cyc);

    // Collect FreeRTOS task stack high-water marks (minimum free words) + main stack high-water.
    const std::uint32_t hwm_high =
        static_cast<std::uint32_t>(uxTaskGetStackHighWaterMark(g_high_handle));
    const std::uint32_t hwm_norm =
        static_cast<std::uint32_t>(uxTaskGetStackHighWaterMark(g_norm_handle));
    const std::uint32_t hwm_low =
        static_cast<std::uint32_t>(uxTaskGetStackHighWaterMark(g_low_handle));
    const std::uint32_t hwm_cons = static_cast<std::uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
    const bool sent_ok = check_sentinels();
    const bool ring_corrupt = g_ring.corrupt();

    if (!sent_ok || ring_corrupt || stats.bad_records != 0U || tot_acc != stats.delivered ||
        tot_att != (tot_acc + tot_drp) || hp_att == 0U || hp_acc != hp_att || hp_drp != 0U ||
        stats.high_prio_delivered != hp_att || p2_low_drp == 0U || nested_cnt == 0U ||
        isr_acc == 0U || stats.isr_flag_delivered != isr_acc || aborted == 0U || abort_err != 0U ||
        stats.bin_frames_sent < 64U || g_dma_ctx.dma_bytes == 0U || g_dma_ctx.dma_transfers == 0U ||
        hwm_high == 0U || hwm_norm == 0U || hwm_low == 0U || hwm_cons == 0U)
    {
        ++failures;
    }

    // Print metrics in two bounded chunks so each call stays well within usart1_printf's 256B buf.
    usart1_printf("CLIO_HW_METRICS attempted=%" PRIu64 " accepted=%" PRIu64 " delivered=%" PRIu64
                  " dropped=%" PRIu64 " p2_low_dropped=%" PRIu32 " aborted=%" PRIu32
                  " tim2=%" PRIu32 " tim3=%" PRIu32 " nested_isr=%" PRIu32 " isr_flag_del=%" PRIu64
                  " high_prio_attempted=%" PRIu32 " high_prio_delivered=%" PRIu64,
                  tot_att, tot_acc, stats.delivered, tot_drp, p2_low_drp, aborted, tim2_cnt,
                  tim3_cnt, nested_cnt, stats.isr_flag_delivered, hp_att,
                  stats.high_prio_delivered);
    usart1_printf(" dma_bytes=%" PRIu64 " dma_transfers=%" PRIu32 " dma_bps=%" PRIu64
                  " bin_frames=%" PRIu64 " hwm_high_w=%" PRIu32 " hwm_norm_w=%" PRIu32
                  " hwm_low_w=%" PRIu32 " hwm_cons_w=%" PRIu32 " msp_hw=%" PRIu32
                  " sentinels_ok=%d ring_corrupt=%d bad_records=%" PRIu64 "\n",
                  g_dma_ctx.dma_bytes, g_dma_ctx.dma_transfers, dma_bps, stats.bin_frames_sent,
                  hwm_high, hwm_norm, hwm_low, hwm_cons, stack_high_water_bytes(), sent_ok ? 1 : 0,
                  ring_corrupt ? 1 : 0, stats.bad_records);

    if (failures == 0U)
    {
        usart1_puts("CLIO_HW_RESULT PASS\n");
    }
    else
    {
        usart1_printf("CLIO_HW_RESULT FAIL failures=%" PRIu32 "\n", failures);
    }

    led_set(false);
    for (;;)
    {
        vTaskDelay(1000);
    }
}

} // namespace

extern "C" void freertos_assert_failed(const char* file, int line)
{
    __asm__ volatile("cpsid i" ::: "memory");
    clio::hw::f407::usart1_printf("CLIO_HW_RESULT FAIL reason=freertos_assert file=%s line=%d\n",
                                  file != nullptr ? file : "?", line);
    for (;;)
    {
        __asm__ volatile("wfi");
    }
}

extern "C" void vApplicationGetIdleTaskMemory(StaticTask_t** ppxIdleTaskTCBBuffer,
                                              StackType_t** ppxIdleTaskStackBuffer,
                                              uint32_t* pulIdleTaskStackSize)
{
    *ppxIdleTaskTCBBuffer = &g_idle_tcb;
    *ppxIdleTaskStackBuffer = g_idle_stack;
    *pulIdleTaskStackSize = configMINIMAL_STACK_SIZE;
}

extern "C" void vApplicationStackOverflowHook(TaskHandle_t /*xTask*/, char* pcTaskName)
{
    __asm__ volatile("cpsid i" ::: "memory");
    clio::hw::f407::usart1_printf("CLIO_HW_RESULT FAIL reason=stack_overflow task=%s\n",
                                  pcTaskName != nullptr ? pcTaskName : "?");
    for (;;)
    {
        __asm__ volatile("wfi");
    }
}

int main()
{
    init_sentinels();
    clock_init_168mhz();
    dwt_init();
    led_init();
    usart1_init(115200U);
    usart1_dma_init(8U);

    // Brief settle delay so host serial listener is attached cleanly after reset.
    delay_ms(200U);
    led_set(true);

    usart1_puts("CLIO_HW_START target=stm32f407 kernel=freertos mode=qual sysclk=168000000\n");

    if (g_ring.init(g_mem.ring_buf, static_cast<std::uint32_t>(sizeof(g_mem.ring_buf)), 2048U) !=
        clio::status::ok)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=ring_init\n");
        for (;;)
        {
            __asm__ volatile("wfi");
        }
    }

    g_clk = clio::adapters::freertos::make_clock_source();
    g_ctx = clio::adapters::freertos::make_context_source();
    if (g_logger.init(g_ring, &g_clk, &g_ctx) != clio::status::ok)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=logger_init\n");
        for (;;)
        {
            __asm__ volatile("wfi");
        }
    }
    g_logger.set_priority_level(clio::level::error);

    g_dma_ctx.sink = &g_stream_sink;
    g_dma_ctx.dma_bytes = 0U;
    g_dma_ctx.dma_transfers = 0U;
    usart1_dma_set_tc_callback(dma_tc_trampoline, &g_dma_ctx);
    clio::sinks::transport tr{dma_write_cb, dma_ready_cb, &g_dma_ctx};
    clio::sinks::stream_sink_config scfg{};
    scfg.transport_notifies = true;
    scfg.start_connected = true;
    if (g_stream_sink.init(tr, g_mem.staging_buf, sizeof(g_mem.staging_buf), scfg) !=
        clio::status::ok)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=sink_init\n");
        for (;;)
        {
            __asm__ volatile("wfi");
        }
    }

    g_high_handle = xTaskCreateStatic(high_prod_task, "high_prod", k_prod_stack_words, nullptr, 3,
                                      g_high_stack, &g_high_tcb);
    g_norm_handle = xTaskCreateStatic(norm_prod_task, "norm_prod", k_prod_stack_words, nullptr, 2,
                                      g_norm_stack, &g_norm_tcb);
    g_low_handle = xTaskCreateStatic(low_prod_task, "low_prod", k_prod_stack_words, nullptr, 1,
                                     g_low_stack, &g_low_tcb);
    g_cons_handle = xTaskCreateStatic(consumer_task, "consumer", k_cons_stack_words, nullptr, 2,
                                      g_cons_stack, &g_cons_tcb);

    if (g_high_handle == nullptr || g_norm_handle == nullptr || g_low_handle == nullptr ||
        g_cons_handle == nullptr)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=task_create\n");
        for (;;)
        {
            __asm__ volatile("wfi");
        }
    }

    vTaskStartScheduler();
    usart1_puts("CLIO_HW_RESULT FAIL reason=scheduler_returned\n");
    for (;;)
    {
        __asm__ volatile("wfi");
    }
}
