// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/log/logger.hpp"
#include "clio/sinks/stream_sink.hpp"
#include "stm32f407_bsp.hpp"

#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace
{

using namespace clio::hw::f407;

constexpr std::uint64_t k_sentinel_word = 0xCAFEBABEDEADBEEFULL;
constexpr std::size_t k_sentinel_words = 8U;

struct alignas(8) guarded_ring_storage
{
    std::uint64_t head_guard[k_sentinel_words];
    alignas(8) std::uint8_t ring_buf[8192];
    std::uint64_t mid_guard[k_sentinel_words];
    alignas(8) std::uint8_t staging_buf[2048];
    std::uint64_t tail_guard[k_sentinel_words];
    alignas(8) std::uint8_t dma_bounce[256];
    std::uint64_t end_guard[k_sentinel_words];
};

guarded_ring_storage g_mem{};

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

#if defined(CLIO_HW_MODE_ENDURANCE) && (CLIO_HW_MODE_ENDURANCE != 0)
// 64-bit monotonic DWT cycle accumulator (safe across 25.56s 32-bit wrap at 168 MHz).
std::uint32_t g_last_dwt = 0U;
std::uint64_t g_total_cycles = 0U;

std::uint64_t monotonic_cycles() noexcept
{
    const std::uint32_t now = dwt_cycles();
    const std::uint32_t delta = now - g_last_dwt;
    g_last_dwt = now;
    g_total_cycles += delta;
    return g_total_cycles;
}
#endif

std::uint64_t clio_clock_read(void*) noexcept
{
    return dwt_cycles();
}

std::uint32_t clio_ctx_id(void*) noexcept
{
    return in_isr() ? 0x100U : 1U;
}

std::uint8_t clio_core_id(void*) noexcept
{
    return 0U;
}

bool clio_in_irq(void*) noexcept
{
    return in_isr();
}

std::uint16_t clio_irq_id(void*) noexcept
{
    std::uint32_t ipsr = 0U;
    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    return static_cast<std::uint16_t>(ipsr & 0x1FFU);
}

const clio::clock_source g_clock_src{
    clio_clock_read,
    nullptr,
    clio::clock_domain{0U, clio::clock_kind::raw_counter, clio::sync_state::unsynchronised, 32U,
                       k_sysclk_hz, 6U},
};
const clio::context_source g_ctx_src{clio_ctx_id, clio_core_id, clio_in_irq, clio_irq_id, nullptr};

// DMA2 Stream 7 transport adapter for clio::sinks::stream_sink.
struct dma_transport_ctx
{
    clio::sinks::stream_sink* sink = nullptr;
    std::atomic<bool> stalled{false};
    std::uint64_t dma_bytes = 0U;
    std::uint32_t dma_transfers = 0U;
};

dma_transport_ctx g_dma_ctx{};

void dma_tc_trampoline(void* ctx) noexcept
{
    auto* c = static_cast<dma_transport_ctx*>(ctx);
    if (c != nullptr && c->sink != nullptr && !c->stalled.load(std::memory_order_relaxed))
    {
        c->sink->notify_writable();
    }
}

std::size_t dma_write_cb(void* ctx, const std::uint8_t* data, std::size_t len) noexcept
{
    auto* c = static_cast<dma_transport_ctx*>(ctx);
    if (c == nullptr || c->stalled.load(std::memory_order_acquire) || usart1_dma_busy())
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
    auto* c = static_cast<dma_transport_ctx*>(ctx);
    return (c != nullptr) && !c->stalled.load(std::memory_order_acquire) && !usart1_dma_busy();
}

// Global Clio instances (caller-owned, zero heap).
clio::buffer::mpsc_ring g_ring;
clio::log::logger g_logger;
clio::sinks::stream_sink g_stream_sink;

template <class... A>
clio::status emit_log(std::uint16_t mod, clio::level lvl, std::uint32_t event_id,
                      const A&... args) noexcept
{
    const clio::detail::site s{
        event_id,
        mod,
        static_cast<std::uint8_t>(lvl),
        clio::wire::kind::log,
    };
    return g_logger.emit(s, args...);
}

// Nested ISR test state.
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
    const clio::status st = emit_log(1U, clio::level::info, 0x1002U, seq, 2U);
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

    // Small busy window (~4 us) to guarantee TIM3 (higher prio) preempts TIM2 regularly.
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
    const clio::status st = emit_log(2U, clio::level::warning, 0x1003U, seq, 3U);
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

struct drain_check_stats
{
    std::uint64_t delivered = 0U;
    std::uint64_t bad_records = 0U;
    std::uint64_t high_prio_delivered = 0U;
    std::uint64_t bin_frames_sent = 0U;
};

void drain_ring(drain_check_stats& out, bool forward_to_dma_sink) noexcept
{
    for (;;)
    {
        const clio::buffer::record_view rv = g_ring.peek();
        if (rv.data == nullptr)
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
        if (parsed.h.lvl >= static_cast<std::uint8_t>(clio::level::critical))
        {
            ++out.high_prio_delivered;
        }
        if (forward_to_dma_sink)
        {
            while (g_stream_sink.consume(parsed, raw) == clio::status::no_space)
            {
                (void)g_stream_sink.poll();
                if (g_dma_ctx.stalled.load(std::memory_order_relaxed))
                {
                    break;
                }
            }
            (void)g_stream_sink.poll();
            ++out.bin_frames_sent;
        }
        g_ring.pop();
    }
    if (forward_to_dma_sink)
    {
        while (g_stream_sink.staged_bytes() > 0U &&
               !g_dma_ctx.stalled.load(std::memory_order_relaxed))
        {
            (void)g_stream_sink.poll();
        }
    }
}

#if !defined(CLIO_HW_MODE_ENDURANCE) || (CLIO_HW_MODE_ENDURANCE == 0)

// Minimal native diagnostic ring baseline (for performance comparison).
struct native_entry
{
    std::uint32_t ts;
    std::uint32_t id;
    std::uint32_t a0;
    std::uint32_t a1;
    std::uint16_t mod;
    std::uint8_t lvl;
    std::uint8_t pad;
};

struct minimal_native_ring
{
    static constexpr std::size_t k_cap = 256U;
    native_entry entries[k_cap]{};
    std::uint32_t head = 0U;
    std::uint32_t tail = 0U;

    bool push(std::uint16_t mod, std::uint8_t lvl, std::uint32_t id, std::uint32_t a0,
              std::uint32_t a1) noexcept
    {
        std::uint32_t primask = 0U;
        __asm__ volatile("mrs %0, primask\ncpsid i" : "=r"(primask)::"memory");
        const std::uint32_t used = head - tail;
        bool ok = false;
        if (used < k_cap)
        {
            native_entry& e = entries[head & (k_cap - 1U)];
            e.ts = dwt_cycles();
            e.id = id;
            e.a0 = a0;
            e.a1 = a1;
            e.mod = mod;
            e.lvl = lvl;
            e.pad = 0U;
            ++head;
            ok = true;
        }
        __asm__ volatile("msr primask, %0" ::"r"(primask) : "memory");
        return ok;
    }
};

minimal_native_ring g_native_ring{};

// Deterministic ABA, reservation abort, and generation-counter correctness on 64-byte ring.
bool run_aba_and_abort_tests(std::uint32_t& aborts_verified) noexcept
{
    alignas(8) std::uint8_t small_buf[64];
    clio::buffer::mpsc_ring r;
    if (r.init(small_buf, sizeof(small_buf)) != clio::status::ok)
    {
        return false;
    }

    // Reserve and abort: consumer must see nothing.
    auto abort_res = r.reserve(12U);
    if (abort_res.data == nullptr)
    {
        return false;
    }
    if (r.abort(abort_res) != clio::status::ok)
    {
        return false;
    }
    ++aborts_verified;
    if (r.peek().data != nullptr)
    {
        return false;
    }

    // Double-abort / post-abort commit must be rejected (token consumed).
    if (r.abort(abort_res) == clio::status::ok || r.commit(abort_res) == clio::status::ok)
    {
        return false;
    }

    // Wrap 300 times on 64-byte ring, verifying generation advancement and payload integrity.
    for (std::uint32_t i = 0U; i < 300U; ++i)
    {
        auto res = r.reserve(12U);
        if (res.data == nullptr)
        {
            return false;
        }
        std::memcpy(res.data, &i, sizeof(i));
        if (r.commit(res) != clio::status::ok)
        {
            return false;
        }
        const clio::buffer::record_view got_view = r.peek();
        if (got_view.data == nullptr || got_view.size != 12U)
        {
            return false;
        }
        std::uint32_t got = 0U;
        std::memcpy(&got, got_view.data, sizeof(got));
        r.pop();
        if (got != i)
        {
            return false;
        }
    }
    return !r.corrupt();
}

void run_perf_benchmarks() noexcept
{
    if (g_ring.init(g_mem.ring_buf, sizeof(g_mem.ring_buf), 1024U) != clio::status::ok)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=bench_ring_init\n");
        return;
    }
    if (g_logger.init(g_ring, &g_clock_src, &g_ctx_src) != clio::status::ok)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=bench_logger_init\n");
        return;
    }
    g_logger.set_priority_level(clio::level::critical);

    constexpr std::uint32_t k_iters = 2000U;
    std::uint32_t clio_min = ~0U;
    std::uint32_t clio_max = 0U;
    std::uint64_t clio_sum = 0U;

    for (std::uint32_t i = 0U; i < k_iters; ++i)
    {
        const std::uint32_t t0 = dwt_cycles();
        const clio::status st = emit_log(0U, clio::level::info, 0x2001U, i, i ^ 0x55AAU);
        const std::uint32_t dt = dwt_cycles() - t0;
        if (st == clio::status::ok)
        {
            if (dt < clio_min)
                clio_min = dt;
            if (dt > clio_max)
                clio_max = dt;
            clio_sum += dt;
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

    // Minimal native baseline benchmark.
    std::uint32_t nat_min = ~0U;
    std::uint32_t nat_max = 0U;
    std::uint64_t nat_sum = 0U;
    g_native_ring.head = 0U;
    g_native_ring.tail = 0U;
    for (std::uint32_t i = 0U; i < k_iters; ++i)
    {
        const std::uint32_t t0 = dwt_cycles();
        (void)g_native_ring.push(0U, 2U, 0x2001U, i, i ^ 0x55AAU);
        const std::uint32_t dt = dwt_cycles() - t0;
        if (dt < nat_min)
            nat_min = dt;
        if (dt > nat_max)
            nat_max = dt;
        nat_sum += dt;
        if ((i & 63U) == 63U)
        {
            g_native_ring.tail = g_native_ring.head;
        }
    }

    // Measure CLIO_CORTEXM_ATOMIC64 PRIMASK critical-section cost directly.
    std::atomic<std::uint64_t> a64{1U};
    std::uint32_t cs_min = ~0U;
    std::uint32_t cs_max = 0U;
    std::uint64_t cs_sum = 0U;
    for (std::uint32_t i = 0U; i < 1000U; ++i)
    {
        std::uint64_t exp = a64.load(std::memory_order_relaxed);
        const std::uint32_t t0 = dwt_cycles();
        (void)a64.compare_exchange_strong(exp, exp + 1U, std::memory_order_acq_rel);
        const std::uint32_t dt = dwt_cycles() - t0;
        if (dt < cs_min)
            cs_min = dt;
        if (dt > cs_max)
            cs_max = dt;
        cs_sum += dt;
    }

    // Measure sustained record throughput (produce + pop 20,000 records).
    constexpr std::uint32_t k_tp_recs = 20000U;
    std::uint32_t tp_ok = 0U;
    const std::uint32_t tp_t0 = dwt_cycles();
    for (std::uint32_t i = 0U; i < k_tp_recs; ++i)
    {
        if (emit_log(0U, clio::level::info, 0x2002U, i) == clio::status::ok)
        {
            ++tp_ok;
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
    const std::uint32_t tp_cyc = dwt_cycles() - tp_t0;
    const std::uint64_t tp_rps =
        (tp_cyc > 0U) ? (static_cast<std::uint64_t>(tp_ok) * k_sysclk_hz) / tp_cyc : 0U;

    // Measure overload (ring full) drop-path latency (must be bounded & non-blocking).
    while (emit_log(0U, clio::level::info, 0x2003U, 0U) == clio::status::ok)
    {
    }
    std::uint32_t ov_min = ~0U;
    std::uint32_t ov_max = 0U;
    std::uint64_t ov_sum = 0U;
    for (std::uint32_t i = 0U; i < 500U; ++i)
    {
        const std::uint32_t t0 = dwt_cycles();
        (void)emit_log(0U, clio::level::info, 0x2003U, i);
        const std::uint32_t dt = dwt_cycles() - t0;
        if (dt < ov_min)
            ov_min = dt;
        if (dt > ov_max)
            ov_max = dt;
        ov_sum += dt;
    }
    while (g_ring.peek().data != nullptr)
    {
        g_ring.pop();
    }

    const std::uint32_t clio_avg = static_cast<std::uint32_t>(clio_sum / k_iters);
    const std::uint32_t nat_avg = static_cast<std::uint32_t>(nat_sum / k_iters);
    const std::uint32_t cs_avg = static_cast<std::uint32_t>(cs_sum / 1000U);
    const std::uint32_t ov_avg = static_cast<std::uint32_t>(ov_sum / 500U);

    usart1_printf("CLIO_HW_PERF clio_min_cyc=%" PRIu32 " clio_avg_cyc=%" PRIu32
                  " clio_max_cyc=%" PRIu32 " clio_avg_ns=%" PRIu64 " native_min_cyc=%" PRIu32
                  " native_avg_cyc=%" PRIu32 " native_max_cyc=%" PRIu32 " native_avg_ns=%" PRIu64
                  " cs_min_cyc=%" PRIu32 " cs_avg_cyc=%" PRIu32 " cs_max_cyc=%" PRIu32
                  " cs_avg_ns=%" PRIu64 " overload_avg_cyc=%" PRIu32 " overload_max_cyc=%" PRIu32
                  " sustained_rps=%" PRIu64 "\n",
                  clio_min, clio_avg, clio_max, cycles_to_ns(clio_avg), nat_min, nat_avg, nat_max,
                  cycles_to_ns(nat_avg), cs_min, cs_avg, cs_max, cycles_to_ns(cs_avg), ov_avg,
                  ov_max, tp_rps);
}

void run_qualification_suite() noexcept
{
    usart1_puts("CLIO_HW_START target=stm32f407 kernel=baremetal mode=qual sysclk=168000000\n");

    std::uint32_t failures = 0U;
    std::uint32_t aborts_verified = 0U;

    // 1. ABA, reservation abort, and generation-counter correctness.
    if (!run_aba_and_abort_tests(aborts_verified))
    {
        usart1_puts("CLIO_HW_CHECK aba_abort=FAIL\n");
        ++failures;
    }
    else
    {
        usart1_puts("CLIO_HW_CHECK aba_abort=PASS\n");
    }

    // 2. Performance benchmarks vs minimal native ring.
    run_perf_benchmarks();

    // 3. Re-init ring, logger, and DMA-backed stream_sink for full concurrency + DMA binary test.
    if (g_ring.init(g_mem.ring_buf, sizeof(g_mem.ring_buf), 1536U) != clio::status::ok)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=ring_init\n");
        return;
    }
    if (g_logger.init(g_ring, &g_clock_src, &g_ctx_src) != clio::status::ok)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=logger_init\n");
        return;
    }
    g_logger.set_priority_level(clio::level::critical);

    g_dma_ctx.sink = &g_stream_sink;
    g_dma_ctx.stalled.store(false, std::memory_order_relaxed);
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
        return;
    }

    // 4. Concurrent foreground + TIM2 (2 kHz, prio 6) + nested TIM3 (5 kHz, prio 3).
    drain_check_stats drain{};
    std::uint64_t fg_attempted = 0U;
    std::uint64_t fg_accepted = 0U;
    std::uint64_t fg_dropped = 0U;
    std::uint64_t hp_attempted = 0U;
    std::uint64_t hp_accepted = 0U;
    std::uint64_t unexpected_drops = 0U;

    g_isr_enable.store(true, std::memory_order_release);
    tim2_start(2000U, 6U, tim2_isr_handler);
    tim3_start(5000U, 3U, tim3_isr_handler);

    // 4a. Loss-free + ring wraparound + stale-head/advancing-tail race stress (4000 fg records).
    for (std::uint32_t i = 0U; i < 4000U; ++i)
    {
        ++fg_attempted;
        if (emit_log(0U, clio::level::info, 0x1001U, i, i * 3U) == clio::status::ok)
        {
            ++fg_accepted;
        }
        else
        {
            ++fg_dropped;
            ++unexpected_drops;
            ++failures;
        }
        if ((i & 7U) == 7U)
        {
            drain_ring(drain, false);
        }
        if ((i & 255U) == 0U)
        {
            auto res = g_ring.reserve(20U);
            if ((res.data != nullptr) && g_ring.abort(res) == clio::status::ok)
            {
                ++aborts_verified;
            }
            else
            {
                ++failures;
            }
        }
    }
    drain_ring(drain, false);

    // 4b. Deliberate saturation + high-priority reserve survival + recovery.
    for (std::uint32_t i = 0U; i < 400U; ++i)
    {
        ++fg_attempted;
        if (emit_log(0U, clio::level::debug, 0x1010U, i) == clio::status::ok)
        {
            ++fg_accepted;
        }
        else
        {
            ++fg_dropped;
        }
    }
    for (std::uint32_t i = 0U; i < 8U; ++i)
    {
        ++fg_attempted;
        ++hp_attempted;
        if (emit_log(0U, clio::level::critical, 0x1011U, i) == clio::status::ok)
        {
            ++fg_accepted;
            ++hp_accepted;
        }
        else
        {
            ++fg_dropped;
            ++unexpected_drops;
            ++failures;
        }
    }
    drain_ring(drain, false);

    // 4c. Recovery check after saturation (128 records, must have 0 drops).
    for (std::uint32_t i = 0U; i < 128U; ++i)
    {
        ++fg_attempted;
        if (emit_log(0U, clio::level::notice, 0x1012U, i) == clio::status::ok)
        {
            ++fg_accepted;
        }
        else
        {
            ++fg_dropped;
            ++unexpected_drops;
            ++failures;
        }
        if ((i & 7U) == 7U)
        {
            drain_ring(drain, false);
        }
    }

    // Stop ISRs cleanly and drain remaining records.
    g_isr_enable.store(false, std::memory_order_release);
    tim2_stop();
    tim3_stop();
    drain_ring(drain, false);

    // 5. Real physical DMA2 Stream 7 binary record transport to host clio_tools decoder!
    usart1_puts("CLIO_BIN_BEGIN\n");
    const std::uint32_t dma_t0 = dwt_cycles();
    for (std::uint32_t i = 0U; i < 96U; ++i)
    {
        ++fg_attempted;
        if (emit_log(static_cast<std::uint16_t>(i & 3U), clio::level::info, 0x4000U + i, i,
                     0xF4070000U + i) == clio::status::ok)
        {
            ++fg_accepted;
        }
        else
        {
            ++fg_dropped;
            ++unexpected_drops;
            ++failures;
        }
    }
    drain_ring(drain, true);
    usart1_dma_wait_idle();
    const std::uint32_t dma_cyc = dwt_cycles() - dma_t0;
    usart1_puts("\nCLIO_BIN_END\n");

    const std::uint64_t isr_acc = g_isr_accepted.load(std::memory_order_relaxed);
    const std::uint64_t isr_drp = g_isr_dropped.load(std::memory_order_relaxed);
    const std::uint64_t isr_tot = isr_acc + isr_drp;
    const std::uint64_t tot_acc = fg_accepted + isr_acc;
    const std::uint64_t tot_drp = fg_dropped + isr_drp;
    const std::uint64_t tot_att = fg_attempted + isr_tot;
    const std::uint32_t isr_avg_cyc =
        (isr_tot > 0U) ? static_cast<std::uint32_t>(g_isr_sum_cyc.load() / isr_tot) : 0U;
    const std::uint64_t dma_bps =
        (dma_cyc > 0U) ? (g_dma_ctx.dma_bytes * k_sysclk_hz) / dma_cyc : 0U;
    const bool sent_ok = check_sentinels();

    if (!sent_ok || tot_acc != drain.delivered || drain.high_prio_delivered != hp_attempted ||
        g_nested_count.load() == 0U || g_ring.corrupt() || drain.bad_records != 0U ||
        unexpected_drops != 0U)
    {
        ++failures;
    }

    usart1_printf(
        "CLIO_HW_METRICS attempted=%" PRIu64 " accepted=%" PRIu64 " delivered=%" PRIu64
        " dropped=%" PRIu64 " unexpected_drops=%" PRIu64 " aborted=%" PRIu32 " tim2=%" PRIu32
        " tim3=%" PRIu32 " nested_isr=%" PRIu32 " isr_avg_cyc=%" PRIu32 " isr_max_cyc=%" PRIu32
        " high_prio_attempted=%" PRIu64 " high_prio_delivered=%" PRIu64 " dma_bytes=%" PRIu64
        " dma_transfers=%" PRIu32 " dma_bps=%" PRIu64 " bin_frames=%" PRIu64 " stack_hw=%" PRIu32
        " stack_total=%" PRIu32 " sentinels_ok=%d ring_corrupt=%d\n",
        tot_att, tot_acc, drain.delivered, tot_drp, unexpected_drops, aborts_verified,
        g_tim2_count.load(), g_tim3_count.load(), g_nested_count.load(), isr_avg_cyc,
        g_isr_max_cyc.load(), hp_attempted, drain.high_prio_delivered, g_dma_ctx.dma_bytes,
        g_dma_ctx.dma_transfers, dma_bps, drain.bin_frames_sent, stack_high_water_bytes(),
        stack_total_bytes(), sent_ok ? 1 : 0, g_ring.corrupt() ? 1 : 0);

    if (failures == 0U)
    {
        usart1_puts("CLIO_HW_RESULT PASS\n");
    }
    else
    {
        usart1_printf("CLIO_HW_RESULT FAIL failures=%" PRIu32 "\n", failures);
    }
}

#else

void run_endurance_campaign() noexcept
{
    constexpr std::uint64_t k_target_seconds = 28800ULL; // 8 hours
    constexpr std::uint64_t k_ckpt_interval_s = 60ULL;   // checkpoint every 60s

    if (g_ring.init(g_mem.ring_buf, sizeof(g_mem.ring_buf), 1536U) != clio::status::ok)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=endurance_ring_init\n");
        return;
    }
    if (g_logger.init(g_ring, &g_clock_src, &g_ctx_src) != clio::status::ok)
    {
        usart1_puts("CLIO_HW_RESULT FAIL reason=endurance_logger_init\n");
        return;
    }
    g_logger.set_priority_level(clio::level::critical);

    g_dma_ctx.sink = &g_stream_sink;
    g_dma_ctx.stalled.store(false, std::memory_order_relaxed);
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
        usart1_puts("CLIO_HW_RESULT FAIL reason=endurance_sink_init\n");
        return;
    }

    usart1_printf("CLIO_HW_START target=stm32f407 kernel=baremetal mode=endurance "
                  "sysclk=168000000 duration_s=%" PRIu64 " ring_bytes=%u reserve_bytes=1536\n",
                  k_target_seconds, static_cast<unsigned>(sizeof(g_mem.ring_buf)));

    g_last_dwt = dwt_cycles();
    g_total_cycles = 0U;

    // Start real hardware nested timer IRQs: TIM2 @ 1 kHz (prio 6), TIM3 @ 2.5 kHz (prio 3).
    g_isr_enable.store(true, std::memory_order_release);
    tim2_start(1000U, 6U, tim2_isr_handler);
    tim3_start(2500U, 3U, tim3_isr_handler);

    drain_check_stats drain{};
    std::uint64_t fg_attempted = 0U;
    std::uint64_t fg_accepted = 0U;
    std::uint64_t fg_dropped = 0U;
    std::uint64_t hp_attempted = 0U;
    std::uint64_t hp_accepted = 0U;
    std::uint64_t unexpected_drops = 0U;
    std::uint64_t aborts_verified = 0U;
    std::uint64_t cycles = 0U;
    std::uint64_t failures = 0U;
    std::uint64_t next_ckpt_s = k_ckpt_interval_s;

    for (;;)
    {
        const std::uint64_t elapsed_s = monotonic_cycles() / k_sysclk_hz;
        if (elapsed_s >= k_target_seconds)
        {
            break;
        }
        ++cycles;
        led_toggle();

        // Phase 0: Loss-free foreground + nested TIM2/TIM3 ISRs with continuous drain.
        for (std::uint32_t i = 0U; i < 64U; ++i)
        {
            ++fg_attempted;
            if (emit_log(0U, clio::level::info, 0x3000U, static_cast<std::uint32_t>(cycles), i) ==
                clio::status::ok)
            {
                ++fg_accepted;
            }
            else
            {
                ++fg_dropped;
                ++unexpected_drops;
                ++failures;
            }
            if ((i & 7U) == 7U)
            {
                drain_ring(drain, false);
            }
        }
        drain_ring(drain, false);

        // Phase 1: Reservation + cancellation (abort) lifecycle.
        {
            auto res = g_ring.reserve(24U);
            if (!(res.data != nullptr) || g_ring.abort(res) != clio::status::ok)
            {
                ++failures;
            }
            else
            {
                ++aborts_verified;
            }
        }

        // Phase 2: Controlled saturation + high-priority reserve survival + recovery.
        for (std::uint32_t i = 0U; i < 320U; ++i)
        {
            ++fg_attempted;
            if (emit_log(0U, clio::level::debug, 0x3001U, static_cast<std::uint32_t>(cycles), i) ==
                clio::status::ok)
            {
                ++fg_accepted;
            }
            else
            {
                ++fg_dropped;
            }
        }
        for (std::uint32_t i = 0U; i < 4U; ++i)
        {
            ++fg_attempted;
            ++hp_attempted;
            if (emit_log(0U, clio::level::critical, 0x3002U, static_cast<std::uint32_t>(cycles),
                         i) == clio::status::ok)
            {
                ++fg_accepted;
                ++hp_accepted;
            }
            else
            {
                ++fg_dropped;
                ++unexpected_drops;
                ++failures;
            }
        }
        drain_ring(drain, false);

        // Post-saturation recovery: 32 records with active drain must have 0 drops.
        for (std::uint32_t i = 0U; i < 32U; ++i)
        {
            ++fg_attempted;
            if (emit_log(0U, clio::level::notice, 0x3003U, static_cast<std::uint32_t>(cycles), i) ==
                clio::status::ok)
            {
                ++fg_accepted;
            }
            else
            {
                ++fg_dropped;
                ++unexpected_drops;
                ++failures;
            }
            if ((i & 7U) == 7U)
            {
                drain_ring(drain, false);
            }
        }
        drain_ring(drain, false);

        if (!check_sentinels() || g_ring.corrupt() || drain.bad_records != 0U)
        {
            ++failures;
        }

        // Periodic 60s checkpoint + live DMA binary frame verification batch.
        const std::uint64_t now_s = monotonic_cycles() / k_sysclk_hz;
        if (now_s >= next_ckpt_s)
        {
            next_ckpt_s = now_s + k_ckpt_interval_s;

            g_isr_enable.store(false, std::memory_order_release);
            delay_us(200U);
            drain_ring(drain, false);

            usart1_puts("CLIO_BIN_BEGIN\n");
            // Exercise DMA transport stall: stage 8 records while transport is stalled
            // (non-blocking), then unstall + notify_writable() and emit 8 more records to verify
            // clean recovery.
            g_dma_ctx.stalled.store(true, std::memory_order_release);
            for (std::uint32_t i = 0U; i < 8U; ++i)
            {
                ++fg_attempted;
                if (emit_log(0U, clio::level::info, 0x3004U, static_cast<std::uint32_t>(now_s),
                             i) == clio::status::ok)
                {
                    ++fg_accepted;
                }
                else
                {
                    ++fg_dropped;
                    ++unexpected_drops;
                    ++failures;
                }
            }
            drain_ring(drain, true);
            if (g_stream_sink.staged_frames() < 8U)
            {
                ++failures;
            }
            g_dma_ctx.stalled.store(false, std::memory_order_release);
            g_stream_sink.notify_writable();
            for (std::uint32_t i = 8U; i < 16U; ++i)
            {
                ++fg_attempted;
                if (emit_log(0U, clio::level::info, 0x3004U, static_cast<std::uint32_t>(now_s),
                             i) == clio::status::ok)
                {
                    ++fg_accepted;
                }
                else
                {
                    ++fg_dropped;
                    ++unexpected_drops;
                    ++failures;
                }
            }
            drain_ring(drain, true);
            usart1_dma_wait_idle();
            usart1_puts("\nCLIO_BIN_END\n");

            const std::uint64_t isr_acc = g_isr_accepted.load(std::memory_order_relaxed);
            const std::uint64_t isr_drp = g_isr_dropped.load(std::memory_order_relaxed);
            const std::uint64_t tot_acc = fg_accepted + isr_acc;
            const std::uint64_t tot_drp = fg_dropped + isr_drp;
            const std::uint64_t tot_att = fg_attempted + isr_acc + isr_drp;
            if (tot_acc != drain.delivered)
            {
                ++failures;
            }

            usart1_printf(
                "CLIO_ENDURANCE_CKPT elapsed_s=%" PRIu64 " cycles=%" PRIu64 " attempted=%" PRIu64
                " accepted=%" PRIu64 " delivered=%" PRIu64 " dropped=%" PRIu64
                " unexpected_drops=%" PRIu64 " aborted=%" PRIu64 " nested_isr=%" PRIu32
                " hp_att=%" PRIu64 " hp_del=%" PRIu64 " dma_bytes=%" PRIu64 " stack_hw=%" PRIu32
                " sentinels_ok=%d corrupt=%d failures=%" PRIu64 "\n",
                now_s, cycles, tot_att, tot_acc, drain.delivered, tot_drp, unexpected_drops,
                aborts_verified, g_nested_count.load(std::memory_order_relaxed), hp_attempted,
                drain.high_prio_delivered, g_dma_ctx.dma_bytes, stack_high_water_bytes(),
                check_sentinels() ? 1 : 0, g_ring.corrupt() ? 1 : 0, failures);

            g_isr_enable.store(true, std::memory_order_release);
        }
    }

    g_isr_enable.store(false, std::memory_order_release);
    tim2_stop();
    tim3_stop();
    drain_ring(drain, false);

    const std::uint64_t final_s = monotonic_cycles() / k_sysclk_hz;
    const std::uint64_t isr_acc = g_isr_accepted.load(std::memory_order_relaxed);
    const std::uint64_t isr_drp = g_isr_dropped.load(std::memory_order_relaxed);
    const std::uint64_t tot_acc = fg_accepted + isr_acc;
    const std::uint64_t tot_drp = fg_dropped + isr_drp;
    const std::uint64_t tot_att = fg_attempted + isr_acc + isr_drp;
    const bool sent_ok = check_sentinels();
    if (!sent_ok || tot_acc != drain.delivered || drain.high_prio_delivered != hp_attempted ||
        unexpected_drops != 0U || g_ring.corrupt() || drain.bad_records != 0U)
    {
        ++failures;
    }

    usart1_printf("CLIO_ENDURANCE_DONE elapsed_s=%" PRIu64 " cycles=%" PRIu64 " attempted=%" PRIu64
                  " accepted=%" PRIu64 " delivered=%" PRIu64 " dropped=%" PRIu64
                  " unexpected_drops=%" PRIu64 " aborted=%" PRIu64 " tim2=%" PRIu32 " tim3=%" PRIu32
                  " nested_isr=%" PRIu32 " hp_att=%" PRIu64 " hp_del=%" PRIu64 " dma_bytes=%" PRIu64
                  " bin_frames=%" PRIu64 " stack_hw=%" PRIu32
                  " sentinels_ok=%d corrupt=%d failures=%" PRIu64 "\n",
                  final_s, cycles, tot_att, tot_acc, drain.delivered, tot_drp, unexpected_drops,
                  aborts_verified, g_tim2_count.load(std::memory_order_relaxed),
                  g_tim3_count.load(std::memory_order_relaxed),
                  g_nested_count.load(std::memory_order_relaxed), hp_attempted,
                  drain.high_prio_delivered, g_dma_ctx.dma_bytes, drain.bin_frames_sent,
                  stack_high_water_bytes(), sent_ok ? 1 : 0, g_ring.corrupt() ? 1 : 0, failures);

    if (failures == 0U)
    {
        usart1_puts("CLIO_HW_RESULT PASS\n");
    }
    else
    {
        usart1_printf("CLIO_HW_RESULT FAIL failures=%" PRIu64 "\n", failures);
    }
}

#endif

} // namespace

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

#if defined(CLIO_HW_MODE_ENDURANCE) && (CLIO_HW_MODE_ENDURANCE != 0)
    run_endurance_campaign();
#else
    run_qualification_suite();
#endif

    led_set(false);
    for (;;)
    {
        __asm__ volatile("wfi");
    }
}
