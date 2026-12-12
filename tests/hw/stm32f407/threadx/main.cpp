// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/adapters/rtos/threadx.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/core/clock.hpp"
#include "clio/core/descriptor.hpp"
#include "clio/core/wire.hpp"
#include "clio/log/logger.hpp"
#include "clio/sinks/stream_sink.hpp"
#include "stm32f407_bsp.hpp"

#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <tx_api.h>

extern "C"
{
    void _tx_thread_stack_analyze(TX_THREAD* thread_ptr);
    void tx_application_define(void* first_unused_memory);
}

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

// DWT microsecond clock source for Clio logger.
std::uint64_t clio_dwt_us(void*) noexcept
{
    return static_cast<std::uint64_t>(dwt_cycles()) / (k_sysclk_hz / 1000000U);
}

bool clio_in_isr_cb(void*) noexcept
{
    return in_isr();
}

clio::clock_source make_dwt_clock() noexcept
{
    clio::clock_source clk{};
    clk.read = &clio_dwt_us;
    clk.domain.id = 0U;
    clk.domain.kind = clio::clock_kind::monotonic;
    clk.domain.sync = clio::sync_state::unsynchronised;
    clk.domain.counter_bits = 32U;
    clk.domain.frequency_hz = 1000000ULL;
    clk.domain.uncertainty_ns = 1000U;
    return clk;
}

const clio::clock_source g_clock = make_dwt_clock();
const clio::context_source g_context = clio::adapters::threadx::make_context_source(clio_in_isr_cb);

// Compile-time site descriptors for structured log records.
constexpr clio::detail::site k_site_hp{0x5001U, 1U, CLIO_LEVEL_CRITICAL, clio::wire::kind::log};
constexpr clio::detail::site k_site_norm{0x5002U, 2U, CLIO_LEVEL_INFO, clio::wire::kind::log};
constexpr clio::detail::site k_site_low{0x5003U, 3U, CLIO_LEVEL_DEBUG, clio::wire::kind::log};
constexpr clio::detail::site k_site_tim2{0x5004U, 4U, CLIO_LEVEL_INFO, clio::wire::kind::log};
constexpr clio::detail::site k_site_tim3{0x5005U, 5U, CLIO_LEVEL_WARNING, clio::wire::kind::log};
constexpr clio::detail::site k_site_bench{0x5006U, 0U, CLIO_LEVEL_INFO, clio::wire::kind::log};
constexpr clio::detail::site k_site_bin{0x5010U, 6U, CLIO_LEVEL_INFO, clio::wire::kind::log};

// Global Clio instances (caller-owned, zero heap).
clio::buffer::mpsc_ring g_ring;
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

// ThreadX static control blocks and stacks (zero dynamic allocation).
constexpr std::size_t k_prod_stack_bytes = 2048U;
constexpr std::size_t k_cons_stack_bytes = 3072U;

TX_THREAD g_hp_thread{};
TX_THREAD g_norm_thread{};
TX_THREAD g_low_thread{};
TX_THREAD g_cons_thread{};
TX_EVENT_FLAGS_GROUP g_events{};

alignas(8) std::uint8_t g_hp_stack[k_prod_stack_bytes]{};
alignas(8) std::uint8_t g_norm_stack[k_prod_stack_bytes]{};
alignas(8) std::uint8_t g_low_stack[k_prod_stack_bytes]{};
alignas(8) std::uint8_t g_cons_stack[k_cons_stack_bytes]{};

constexpr ULONG k_evt_start = 0x01UL;
constexpr ULONG k_evt_hp_done = 0x02UL;
constexpr ULONG k_evt_norm_done = 0x04UL;
constexpr ULONG k_evt_low_done = 0x08UL;
constexpr ULONG k_evt_all_prod_done = (k_evt_hp_done | k_evt_norm_done | k_evt_low_done);

// Concurrent producer & ISR telemetry counters.
std::atomic<bool> g_isr_enable{false};
std::atomic<bool> g_tim2_in_isr{false};
std::atomic<bool> g_pause_drain{false};

std::atomic<std::uint32_t> g_tim2_count{0U};
std::atomic<std::uint32_t> g_tim3_count{0U};
std::atomic<std::uint32_t> g_nested_count{0U};
std::atomic<std::uint32_t> g_isr_accepted{0U};
std::atomic<std::uint32_t> g_isr_dropped{0U};
std::atomic<std::uint32_t> g_isr_max_cyc{0U};
std::atomic<std::uint64_t> g_isr_sum_cyc{0U};

std::atomic<std::uint32_t> g_hp_attempted{0U};
std::atomic<std::uint32_t> g_hp_accepted{0U};
std::atomic<std::uint32_t> g_hp_dropped{0U};

std::atomic<std::uint32_t> g_norm_attempted{0U};
std::atomic<std::uint32_t> g_norm_accepted{0U};
std::atomic<std::uint32_t> g_norm_dropped{0U};
std::atomic<std::uint32_t> g_aborts_verified{0U};
std::atomic<std::uint32_t> g_abort_failures{0U};

std::atomic<std::uint32_t> g_low_attempted{0U};
std::atomic<std::uint32_t> g_low_accepted{0U};
std::atomic<std::uint32_t> g_low_dropped{0U};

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

    // ~4 us window so higher-priority TIM3 reliably preempts TIM2.
    const std::uint32_t spin_start = dwt_cycles();
    while ((dwt_cycles() - spin_start) < 672U)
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

struct drain_stats
{
    std::uint64_t delivered = 0U;
    std::uint64_t bad_records = 0U;
    std::uint64_t high_prio_delivered = 0U;
    std::uint64_t thread_ctx_records = 0U;
    std::uint64_t isr_flag_records = 0U;
    std::uint64_t bin_frames_sent = 0U;
};

void drain_ring(drain_stats& out, bool forward_to_dma_sink) noexcept
{
    for (;;)
    {
        const clio::buffer::record_view rv = g_ring.peek();
        if (rv.data == nullptr || rv.size == 0U)
        {
            break;
        }
        const clio::bytes_view raw{rv.data, rv.size};
        clio::wire::parsed_record parsed{};
        if (clio::wire::parse_record(raw, parsed) != clio::status::ok)
        {
            ++out.bad_records;
            g_ring.pop();
            continue;
        }
        ++out.delivered;
        if (parsed.h.lvl >= CLIO_LEVEL_CRITICAL)
        {
            ++out.high_prio_delivered;
        }
        if ((parsed.h.flags & clio::wire::f_context) != 0U && parsed.opt.context != 0U)
        {
            ++out.thread_ctx_records;
        }
        if ((parsed.h.flags & clio::wire::f_interrupt) != 0U)
        {
            ++out.isr_flag_records;
        }
        if (forward_to_dma_sink)
        {
            for (;;)
            {
                const clio::status cst = g_stream_sink.consume(parsed, raw);
                if (cst == clio::status::ok)
                {
                    ++out.bin_frames_sent;
                    break;
                }
                if (cst != clio::status::no_space)
                {
                    ++out.bad_records;
                    break;
                }
                if (g_stream_sink.poll() != clio::status::ok)
                {
                    ++out.bad_records;
                    break;
                }
            }
            if (g_stream_sink.poll() != clio::status::ok)
            {
                ++out.bad_records;
            }
        }
        g_ring.pop();
    }
    if (forward_to_dma_sink)
    {
        while (g_stream_sink.staged_bytes() > 0U)
        {
            if (g_stream_sink.poll() != clio::status::ok)
            {
                ++out.bad_records;
                break;
            }
        }
    }
}

[[nodiscard]] bool init_clio_pipeline(std::uint32_t reserve_bytes) noexcept
{
    if (g_ring.init(g_mem.ring_buf, static_cast<std::uint32_t>(sizeof(g_mem.ring_buf)),
                    reserve_bytes, nullptr) != clio::status::ok)
    {
        return false;
    }
    if (g_logger.init(g_ring, &g_clock, &g_context) != clio::status::ok)
    {
        return false;
    }
    g_logger.set_priority_level(clio::level::critical);

    g_dma_ctx.sink = &g_stream_sink;
    g_dma_ctx.dma_bytes = 0U;
    g_dma_ctx.dma_transfers = 0U;
    usart1_dma_set_tc_callback(dma_tc_trampoline, &g_dma_ctx);

    const clio::sinks::transport tr{dma_write_cb, dma_ready_cb, &g_dma_ctx};
    clio::sinks::stream_sink_config scfg{};
    scfg.transport_notifies = true;
    scfg.start_connected = true;
    return g_stream_sink.init(tr, g_mem.staging_buf, sizeof(g_mem.staging_buf), scfg) ==
           clio::status::ok;
}

void run_perf_benchmarks() noexcept
{
    if (!init_clio_pipeline(1024U))
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=bench_init\n");
        return;
    }

    constexpr std::uint32_t k_iters = 2000U;
    std::uint32_t clio_min = ~0U;
    std::uint32_t clio_max = 0U;
    std::uint64_t clio_sum = 0U;
    std::uint32_t clio_ok = 0U;

    for (std::uint32_t i = 0U; i < k_iters; ++i)
    {
        const std::uint32_t t0 = dwt_cycles();
        const clio::status st = g_logger.emit(k_site_bench, i, i ^ 0x55AAU);
        const std::uint32_t dt = dwt_cycles() - t0;
        if (st == clio::status::ok)
        {
            if (dt < clio_min)
            {
                clio_min = dt;
            }
            if (dt > clio_max)
            {
                clio_max = dt;
            }
            clio_sum += dt;
            ++clio_ok;
        }
        if ((i & 63U) == 63U)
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

    // Measure overload drop-path latency (bounded, non-blocking).
    while (g_logger.emit(k_site_low, 0U, 0U) == clio::status::ok)
    {
    }
    std::uint32_t ov_min = ~0U;
    std::uint32_t ov_max = 0U;
    std::uint64_t ov_sum = 0U;
    constexpr std::uint32_t k_ov_iters = 500U;
    for (std::uint32_t i = 0U; i < k_ov_iters; ++i)
    {
        const std::uint32_t t0 = dwt_cycles();
        const clio::status st = g_logger.emit(k_site_low, i, 0U);
        const std::uint32_t dt = dwt_cycles() - t0;
        if (st != clio::status::ok)
        {
            if (dt < ov_min)
            {
                ov_min = dt;
            }
            if (dt > ov_max)
            {
                ov_max = dt;
            }
            ov_sum += dt;
        }
    }
    while (g_ring.peek().data != nullptr)
    {
        g_ring.pop();
    }

    const std::uint32_t clio_avg =
        (clio_ok > 0U) ? static_cast<std::uint32_t>(clio_sum / clio_ok) : 0U;
    const std::uint32_t ov_avg = static_cast<std::uint32_t>(ov_sum / k_ov_iters);

    usart1_printf("CLIO_HW_PERF clio_min_cyc=%" PRIu32 " clio_avg_cyc=%" PRIu32
                  " clio_max_cyc=%" PRIu32 " clio_avg_ns=%" PRIu64 " overload_min_cyc=%" PRIu32
                  " overload_avg_cyc=%" PRIu32 " overload_max_cyc=%" PRIu32 "\n",
                  clio_min, clio_avg, clio_max, cycles_to_ns(clio_avg), ov_min, ov_avg, ov_max);
}

[[nodiscard]] std::uint32_t thread_stack_used_bytes(TX_THREAD& t) noexcept
{
    _tx_thread_stack_analyze(&t);
    if (t.tx_thread_stack_end == nullptr || t.tx_thread_stack_highest_ptr == nullptr)
    {
        return 0U;
    }
    const auto end_addr = reinterpret_cast<std::uintptr_t>(t.tx_thread_stack_end);
    const auto high_addr = reinterpret_cast<std::uintptr_t>(t.tx_thread_stack_highest_ptr);
    if (end_addr < high_addr)
    {
        return 0U;
    }
    return static_cast<std::uint32_t>(end_addr - high_addr + 1U);
}

// High-priority producer thread (prio 4): emits critical records that must survive saturation.
void hp_producer_entry(ULONG /*arg*/) noexcept
{
    ULONG actual = 0UL;
    if (tx_event_flags_get(&g_events, k_evt_start, TX_AND, &actual, TX_WAIT_FOREVER) != TX_SUCCESS)
    {
        return;
    }

    constexpr std::uint32_t k_hp_count = 64U;
    for (std::uint32_t i = 0U; i < k_hp_count; ++i)
    {
        g_hp_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_hp, i, 0xC0DE0000U + i) == clio::status::ok)
        {
            g_hp_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_hp_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
        (void)tx_thread_sleep(4UL);
    }

    (void)tx_event_flags_set(&g_events, k_evt_hp_done, TX_OR);
}

// Normal-priority producer thread (prio 8): structured records + reservation/abort cycles.
void norm_producer_entry(ULONG /*arg*/) noexcept
{
    ULONG actual = 0UL;
    if (tx_event_flags_get(&g_events, k_evt_start, TX_AND, &actual, TX_WAIT_FOREVER) != TX_SUCCESS)
    {
        return;
    }

    constexpr std::uint32_t k_norm_count = 320U;
    for (std::uint32_t i = 0U; i < k_norm_count; ++i)
    {
        g_norm_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_norm, i, i * 3U) == clio::status::ok)
        {
            g_norm_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_norm_dropped.fetch_add(1U, std::memory_order_relaxed);
        }

        if ((i & 15U) == 0U)
        {
            clio::buffer::reservation res = g_ring.reserve(24U, false);
            if (res)
            {
                if (g_ring.abort(res) == clio::status::ok)
                {
                    g_aborts_verified.fetch_add(1U, std::memory_order_relaxed);
                }
                else
                {
                    g_abort_failures.fetch_add(1U, std::memory_order_relaxed);
                }
            }
        }
        if ((i & 7U) == 7U)
        {
            (void)tx_thread_sleep(2UL);
        }
    }

    (void)tx_event_flags_set(&g_events, k_evt_norm_done, TX_OR);
}

// Low-priority producer thread (prio 12): burst/saturation traffic.
void low_producer_entry(ULONG /*arg*/) noexcept
{
    ULONG actual = 0UL;
    if (tx_event_flags_get(&g_events, k_evt_start, TX_AND, &actual, TX_WAIT_FOREVER) != TX_SUCCESS)
    {
        return;
    }

    // Phase A: normal background debug traffic.
    for (std::uint32_t i = 0U; i < 160U; ++i)
    {
        g_low_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_low, i, 0x10U) == clio::status::ok)
        {
            g_low_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_low_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
        if ((i & 15U) == 15U)
        {
            (void)tx_thread_sleep(2UL);
        }
    }

    // Phase B: deliberate saturation burst while consumer pauses briefly.
    // Non-reserve capacity (6656 B) fills with debug records while high-priority
    // critical records continue to succeed inside the 1536 B priority reserve.
    g_pause_drain.store(true, std::memory_order_release);
    for (std::uint32_t i = 0U; i < 400U; ++i)
    {
        g_low_attempted.fetch_add(1U, std::memory_order_relaxed);
        if (g_logger.emit(k_site_low, 1000U + i, 0x20U) == clio::status::ok)
        {
            g_low_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_low_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
    }
    g_pause_drain.store(false, std::memory_order_release);

    (void)tx_event_flags_set(&g_events, k_evt_low_done, TX_OR);
}

// Consumer + orchestrator thread (prio 8).
void consumer_entry(ULONG /*arg*/) noexcept
{
    usart1_puts("CLIO_HW_START target=stm32f407 kernel=threadx mode=qual sysclk=168000000\n");

    std::uint32_t failures = 0U;

    // 1. Isolated DWT latency benchmark.
    run_perf_benchmarks();

    // 2. Re-init ring (8192 B, 1536 B priority reserve), logger, and DMA stream_sink.
    if (!init_clio_pipeline(1536U))
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=pipeline_init\n");
        led_set(false);
        (void)tx_thread_sleep(TX_WAIT_FOREVER);
        return;
    }

    // 3. Start real nested hardware timer ISRs: TIM2 (prio 6, 1500 Hz) preempted by TIM3 (prio 3,
    // 3500 Hz).
    g_isr_enable.store(true, std::memory_order_release);
    tim2_start(1500U, 6U, tim2_isr_handler);
    tim3_start(3500U, 3U, tim3_isr_handler);

    // 4. Release all 3 ThreadX producer threads concurrently with TIM2/TIM3 ISRs.
    if (tx_event_flags_set(&g_events, k_evt_start, TX_OR) != TX_SUCCESS)
    {
        ++failures;
    }

    drain_stats drain{};
    for (;;)
    {
        if (!g_pause_drain.load(std::memory_order_acquire))
        {
            drain_ring(drain, false);
        }

        ULONG actual = 0UL;
        if (tx_event_flags_get(&g_events, k_evt_all_prod_done, TX_AND, &actual, TX_NO_WAIT) ==
            TX_SUCCESS)
        {
            break;
        }
        (void)tx_thread_sleep(1UL);
    }

    // 5. Stop ISRs cleanly and drain all remaining records from the ring.
    g_isr_enable.store(false, std::memory_order_release);
    tim2_stop();
    tim3_stop();
    drain_ring(drain, false);

    // 6. Emit final batch of 96 real binary records through stream_sink + DMA2 Stream 7.
    constexpr std::uint32_t k_bin_batch = 96U;
    std::uint32_t bin_accepted = 0U;
    std::uint32_t bin_dropped = 0U;

    usart1_puts("CLIO_BIN_BEGIN\n");
    const std::uint32_t dma_t0 = dwt_cycles();
    for (std::uint32_t i = 0U; i < k_bin_batch; ++i)
    {
        if (g_logger.emit(k_site_bin, i, 0xF4070000U + i) == clio::status::ok)
        {
            ++bin_accepted;
        }
        else
        {
            ++bin_dropped;
            ++failures;
        }
    }
    drain_ring(drain, true);
    usart1_dma_wait_idle();
    const std::uint32_t dma_cyc = dwt_cycles() - dma_t0;
    usart1_puts("\nCLIO_BIN_END\n");

    // 7. Collect counters, stack high-water marks, and verify all invariants.
    const std::uint64_t hp_att = g_hp_attempted.load(std::memory_order_relaxed);
    const std::uint64_t hp_acc = g_hp_accepted.load(std::memory_order_relaxed);
    const std::uint64_t hp_drp = g_hp_dropped.load(std::memory_order_relaxed);
    const std::uint64_t norm_acc = g_norm_accepted.load(std::memory_order_relaxed);
    const std::uint64_t norm_drp = g_norm_dropped.load(std::memory_order_relaxed);
    const std::uint64_t low_acc = g_low_accepted.load(std::memory_order_relaxed);
    const std::uint64_t low_drp = g_low_dropped.load(std::memory_order_relaxed);
    const std::uint64_t isr_acc = g_isr_accepted.load(std::memory_order_relaxed);
    const std::uint64_t isr_drp = g_isr_dropped.load(std::memory_order_relaxed);

    const std::uint64_t tot_acc = hp_acc + norm_acc + low_acc + isr_acc + bin_accepted;
    const std::uint64_t tot_drp = hp_drp + norm_drp + low_drp + isr_drp + bin_dropped;
    const std::uint64_t tot_att = tot_acc + tot_drp;

    const std::uint64_t isr_tot = isr_acc + isr_drp;
    const std::uint32_t isr_avg_cyc =
        (isr_tot > 0U) ? static_cast<std::uint32_t>(g_isr_sum_cyc.load() / isr_tot) : 0U;
    const std::uint64_t dma_bps =
        (dma_cyc > 0U) ? (g_dma_ctx.dma_bytes * k_sysclk_hz) / dma_cyc : 0U;

    const std::uint32_t aborts = g_aborts_verified.load(std::memory_order_relaxed);
    const std::uint32_t nested = g_nested_count.load(std::memory_order_relaxed);
    const bool sent_ok = check_sentinels();
    const bool ring_corrupt = g_ring.corrupt();

    const std::uint32_t hp_stk_hw = thread_stack_used_bytes(g_hp_thread);
    const std::uint32_t norm_stk_hw = thread_stack_used_bytes(g_norm_thread);
    const std::uint32_t low_stk_hw = thread_stack_used_bytes(g_low_thread);
    const std::uint32_t cons_stk_hw = thread_stack_used_bytes(g_cons_thread);

    if (!sent_ok || ring_corrupt || drain.bad_records != 0U || tot_acc != drain.delivered ||
        hp_att == 0U || hp_drp != 0U || drain.high_prio_delivered != hp_att || nested == 0U ||
        aborts == 0U || g_abort_failures.load(std::memory_order_relaxed) != 0U ||
        drain.bin_frames_sent < 64U || drain.thread_ctx_records == 0U ||
        drain.isr_flag_records == 0U)
    {
        ++failures;
    }

    // Split across two prints to stay well below stm32f407_bsp's 256-byte printf buffer.
    usart1_printf("CLIO_HW_METRICS attempted=%" PRIu64 " accepted=%" PRIu64 " delivered=%" PRIu64
                  " dropped=%" PRIu64 " aborted=%" PRIu32 " tim2=%" PRIu32 " tim3=%" PRIu32
                  " nested_isr=%" PRIu32 " isr_avg_cyc=%" PRIu32 " isr_max_cyc=%" PRIu32
                  " high_prio_attempted=%" PRIu64 " high_prio_delivered=%" PRIu64,
                  tot_att, tot_acc, drain.delivered, tot_drp, aborts, g_tim2_count.load(),
                  g_tim3_count.load(), nested, isr_avg_cyc, g_isr_max_cyc.load(), hp_att,
                  drain.high_prio_delivered);

    usart1_printf(" dma_bytes=%" PRIu64 " dma_transfers=%" PRIu32 " dma_bps=%" PRIu64
                  " bin_frames=%" PRIu64 " msp_hw=%" PRIu32 " stk_hp=%" PRIu32 " stk_norm=%" PRIu32
                  " stk_low=%" PRIu32 " stk_cons=%" PRIu32 " sentinels_ok=%d ring_corrupt=%d\n",
                  g_dma_ctx.dma_bytes, g_dma_ctx.dma_transfers, dma_bps, drain.bin_frames_sent,
                  stack_high_water_bytes(), hp_stk_hw, norm_stk_hw, low_stk_hw, cons_stk_hw,
                  sent_ok ? 1 : 0, ring_corrupt ? 1 : 0);

    if (failures == 0U)
    {
        usart1_puts("CLIO_HW_RESULT PASS\n");
    }
    else
    {
        usart1_printf("CLIO_HW_RESULT FAIL failures=%" PRIu32 "\n", failures);
    }

    led_set(false);
    (void)tx_thread_sleep(TX_WAIT_FOREVER);
}

} // namespace

extern "C" void tx_application_define(void* /*first_unused_memory*/)
{
    char evt_name[] = "clio_evts";
    char hp_name[] = "clio_hp";
    char norm_name[] = "clio_norm";
    char low_name[] = "clio_low";
    char cons_name[] = "clio_cons";

    UINT st = tx_event_flags_create(&g_events, evt_name);
    if (st != TX_SUCCESS)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=evt_create\n");
        return;
    }

    st = tx_thread_create(&g_hp_thread, hp_name, hp_producer_entry, 0UL, g_hp_stack,
                          sizeof(g_hp_stack), 4U, 4U, TX_NO_TIME_SLICE, TX_AUTO_START);
    if (st != TX_SUCCESS)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=hp_thread_create\n");
        return;
    }

    st = tx_thread_create(&g_norm_thread, norm_name, norm_producer_entry, 0UL, g_norm_stack,
                          sizeof(g_norm_stack), 8U, 8U, 2UL, TX_AUTO_START);
    if (st != TX_SUCCESS)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=norm_thread_create\n");
        return;
    }

    st = tx_thread_create(&g_low_thread, low_name, low_producer_entry, 0UL, g_low_stack,
                          sizeof(g_low_stack), 12U, 12U, 2UL, TX_AUTO_START);
    if (st != TX_SUCCESS)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=low_thread_create\n");
        return;
    }

    st = tx_thread_create(&g_cons_thread, cons_name, consumer_entry, 0UL, g_cons_stack,
                          sizeof(g_cons_stack), 8U, 8U, 2UL, TX_AUTO_START);
    if (st != TX_SUCCESS)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=cons_thread_create\n");
        return;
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

    tx_kernel_enter();

    // Unreachable.
    for (;;)
    {
        __asm__ volatile("wfi");
    }
}
