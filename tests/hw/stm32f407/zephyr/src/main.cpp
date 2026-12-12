// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Physical STM32F407ZGT6 (FK407M2-ZGT6) Zephyr RTOS qualification application.
// Exercises Clio over real Zephyr multi-priority threads, a hardware timer ISR
// (k_timer expiry handler), caller-owned sentinel-guarded memory, ring wraparound,
// reservation/commit/abort/stale-token rejection, priority_reserve saturation and
// recovery, DWT cycle-counter latency, thread stack high-water marks, and real
// COBS+CRC32+0x00 binary framing via stream_sink over physical USART1.

#include "clio/adapters/rtos/zephyr.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/core/descriptor.hpp"
#include "clio/core/wire.hpp"
#include "clio/log/logger.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/stream_sink.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/timing/timing.h>

namespace
{

constexpr std::uint64_t k_sentinel_pre = 0xD1E5A7E012345678ULL;
constexpr std::uint64_t k_sentinel_post = 0xCAFEBABE87654321ULL;

template <std::size_t N>
struct guarded_buffer
{
    alignas(8) std::uint64_t pre_guard = k_sentinel_pre;
    alignas(8) std::array<std::uint8_t, N> data{};
    alignas(8) std::uint64_t post_guard = k_sentinel_post;

    [[nodiscard]] bool ok() const noexcept
    {
        return pre_guard == k_sentinel_pre && post_guard == k_sentinel_post;
    }
};

constexpr std::uint32_t k_ring_capacity = 2048U;
constexpr std::uint32_t k_ring_priority_reserve = 512U;
constexpr std::size_t k_staging_capacity = 4096U;

// Producer identifiers carried as arg0 in structured records.
constexpr std::uint32_t k_prod_high = 0U;
constexpr std::uint32_t k_prod_norm = 1U;
constexpr std::uint32_t k_prod_low = 2U;
constexpr std::uint32_t k_prod_isr = 3U;
constexpr std::uint32_t k_num_prods = 4U;

// Structured diagnostic record sites (wire::kind::log).
constexpr clio::detail::site k_site_high{
    0x40700001U, 1U, static_cast<std::uint8_t>(clio::level::error), clio::wire::kind::log};
constexpr clio::detail::site k_site_norm{
    0x40700002U, 1U, static_cast<std::uint8_t>(clio::level::info), clio::wire::kind::log};
constexpr clio::detail::site k_site_low{
    0x40700003U, 1U, static_cast<std::uint8_t>(clio::level::debug), clio::wire::kind::log};
constexpr clio::detail::site k_site_isr{
    0x40700004U, 2U, static_cast<std::uint8_t>(clio::level::critical), clio::wire::kind::log};
constexpr clio::detail::site k_site_stream{
    0x40700005U, 3U, static_cast<std::uint8_t>(clio::level::info), clio::wire::kind::log};

// Workload parameters: >4000 records through a 2048 B ring forces heavy wraparound.
constexpr std::uint32_t k_p1_high_ops = 1200U;
constexpr std::uint32_t k_p1_norm_ops = 1500U;
constexpr std::uint32_t k_p1_low_ops = 1500U;
constexpr std::uint32_t k_p1_abort_every = 75U; // 20 aborts each from norm + low
constexpr std::uint32_t k_p2_low_flood = 120U;
constexpr std::uint32_t k_p2_high_burst = 6U;
constexpr std::uint32_t k_p2_recovery_ops = 8U;
constexpr std::uint32_t k_p3_thread_records = 64U;

constexpr std::size_t k_worker_stack_size = 2048U;

// Caller-owned buffers with 64-bit guard sentinels before and after.
guarded_buffer<k_ring_capacity> g_ring_buf{};
guarded_buffer<k_staging_capacity> g_staging_buf{};

clio::buffer::mpsc_ring g_ring;
clio::clock_source g_clk{};
clio::context_source g_ctx{};
clio::critical_section g_cs{};
clio::log::logger g_logger;
clio::sinks::stream_sink g_stream_sink;
clio::sinks::dispatcher g_dispatcher;

K_THREAD_STACK_DEFINE(g_high_stack, k_worker_stack_size);
K_THREAD_STACK_DEFINE(g_norm_stack, k_worker_stack_size);
K_THREAD_STACK_DEFINE(g_low_stack, k_worker_stack_size);
K_THREAD_STACK_DEFINE(g_consumer_stack, k_worker_stack_size);

struct k_thread g_high_thread;
struct k_thread g_norm_thread;
struct k_thread g_low_thread;
struct k_thread g_consumer_thread;
struct k_timer g_isr_timer;

// Accounting counters across Phase 1 & Phase 2.
std::atomic<std::uint32_t> g_attempted{0U};
std::atomic<std::uint32_t> g_accepted{0U};
std::atomic<std::uint32_t> g_dropped{0U};
std::atomic<std::uint32_t> g_aborted{0U};
std::atomic<std::uint32_t> g_isr_accepted{0U};
std::atomic<std::uint32_t> g_isr_seq{0U};
std::atomic<std::uint32_t> g_isr_non_isr_err{0U};
std::atomic<std::uint32_t> g_high_attempted{0U};
std::atomic<std::uint32_t> g_high_accepted{0U};
std::atomic<std::uint32_t> g_delivered{0U};
std::atomic<std::uint32_t> g_high_delivered{0U};
std::atomic<std::uint32_t> g_isr_flag_delivered{0U};
std::atomic<std::uint32_t> g_parse_errors{0U};
std::atomic<std::uint32_t> g_order_errors{0U};

// Phase 2 specific checks.
std::atomic<std::uint32_t> g_p2_low_dropped{0U};
std::atomic<std::uint32_t> g_p2_high_attempted{0U};
std::atomic<std::uint32_t> g_p2_high_accepted{0U};
std::atomic<std::uint32_t> g_p2_high_dropped{0U};
std::atomic<std::uint32_t> g_p2_recovery_accepted{0U};

// Cycle latency tracking for high-priority logger::emit calls.
std::atomic<std::uint64_t> g_submit_min_cyc{UINT64_MAX};
std::atomic<std::uint64_t> g_submit_max_cyc{0U};
std::atomic<std::uint64_t> g_submit_sum_cyc{0U};
std::atomic<std::uint32_t> g_submit_samples{0U};

// Stack high-water tracking (bytes used).
std::atomic<std::size_t> g_prod_stack_used_max{0U};

// Phase coordination flags.
std::atomic<std::uint32_t> g_p1_prods_done{0U};
std::atomic<bool> g_isr_phase1_active{false};
std::atomic<bool> g_isr_phase3_active{false};
std::atomic<bool> g_consumer_paused{false};
std::atomic<bool> g_consumer_is_paused{false};
std::atomic<bool> g_consumer_stop{false};

std::atomic<bool> g_p2_low_go{false};
std::atomic<bool> g_p2_low_done{false};
std::atomic<bool> g_p2_high_go{false};
std::atomic<bool> g_p2_high_done{false};
std::atomic<bool> g_p2_recovery_go{false};
std::atomic<bool> g_p2_recovery_done{false};

// Phase 3 binary UART transport state.
struct uart_tx_ctx
{
    const struct device* dev = nullptr;
    std::uint32_t bytes_written = 0U;
};

uart_tx_ctx g_uart_ctx{};

void record_stack_used(std::size_t stack_total) noexcept
{
    std::size_t unused = 0U;
    if (k_thread_stack_space_get(k_current_get(), &unused) == 0 && unused <= stack_total)
    {
        const std::size_t used = stack_total - unused;
        std::size_t cur = g_prod_stack_used_max.load(std::memory_order_relaxed);
        while (used > cur &&
               !g_prod_stack_used_max.compare_exchange_weak(cur, used, std::memory_order_relaxed))
        {
        }
    }
}

void update_submit_latency(std::uint64_t cyc) noexcept
{
    g_submit_sum_cyc.fetch_add(cyc, std::memory_order_relaxed);
    g_submit_samples.fetch_add(1U, std::memory_order_relaxed);

    std::uint64_t cur_min = g_submit_min_cyc.load(std::memory_order_relaxed);
    while (cyc < cur_min &&
           !g_submit_min_cyc.compare_exchange_weak(cur_min, cyc, std::memory_order_relaxed))
    {
    }
    std::uint64_t cur_max = g_submit_max_cyc.load(std::memory_order_relaxed);
    while (cyc > cur_max &&
           !g_submit_max_cyc.compare_exchange_weak(cur_max, cyc, std::memory_order_relaxed))
    {
    }
}

void uart_write_raw(const struct device* dev, const char* s) noexcept
{
    while (*s != '\0')
    {
        uart_poll_out(dev, static_cast<unsigned char>(*s));
        ++s;
    }
}

std::size_t uart_transport_write(void* ctx, const std::uint8_t* data, std::size_t len) noexcept
{
    auto* u = static_cast<uart_tx_ctx*>(ctx);
    if (u == nullptr || u->dev == nullptr)
    {
        return clio::sinks::k_transport_error;
    }
    for (std::size_t i = 0U; i < len; ++i)
    {
        uart_poll_out(u->dev, data[i]);
    }
    u->bytes_written += static_cast<std::uint32_t>(len);
    return len;
}

bool uart_transport_ready(void* ctx) noexcept
{
    const auto* u = static_cast<const uart_tx_ctx*>(ctx);
    return u != nullptr && u->dev != nullptr;
}

// Phase 0: verify reservation+commit, reservation+abort, and monotonic generation /
// stale-token rejection before launching concurrent RTOS threads.
[[nodiscard]] bool run_phase0_ring_contract() noexcept
{
    if (g_ring.init(g_ring_buf.data.data(), k_ring_capacity, k_ring_priority_reserve, &g_cs) !=
        clio::status::ok)
    {
        return false;
    }

    // 1. Reserve + commit round-trip.
    {
        clio::buffer::reservation r = g_ring.reserve(16U);
        if (!r || r.gen == 0U)
        {
            return false;
        }
        std::memset(r.data, 0x5A, r.size);
        if (g_ring.commit(r) != clio::status::ok)
        {
            return false;
        }
        // Already-consumed token must be rejected.
        if (g_ring.commit(r) != clio::status::invalid_argument)
        {
            return false;
        }
        const clio::buffer::record_view v = g_ring.peek();
        if (v.data == nullptr || v.size != 16U || v.data[0] != 0x5AU)
        {
            return false;
        }
        g_ring.pop();
        if (!g_ring.empty())
        {
            return false;
        }
    }

    // 2. Reserve + abort (cancellation): consumer must skip all aborted slots.
    constexpr std::uint32_t k_p0_aborts = 8U;
    for (std::uint32_t i = 0U; i < k_p0_aborts; ++i)
    {
        clio::buffer::reservation r = g_ring.reserve(24U);
        if (!r)
        {
            return false;
        }
        std::memset(r.data, 0xA5, r.size);
        if (g_ring.abort(r) != clio::status::ok)
        {
            return false;
        }
        if (g_ring.abort(r) != clio::status::invalid_argument)
        {
            return false;
        }
    }
    if (g_ring.peek().data != nullptr || !g_ring.empty())
    {
        return false;
    }
    if (g_ring.stats().aborted != k_p0_aborts)
    {
        return false;
    }

    // 3. Monotonic generation counter and stale-token rejection across recover_stalled()
    //    and recover_all().
    {
        clio::buffer::reservation r1 = g_ring.reserve(32U);
        clio::buffer::reservation r2 = g_ring.reserve(32U);
        if (!r1 || !r2 || r1.gen == 0U || r2.gen <= r1.gen)
        {
            return false;
        }
        if (!g_ring.recover_stalled())
        {
            return false;
        }
        // r1 was recovered/discarded: committing it must fail with no_space.
        if (g_ring.commit(r1) != clio::status::no_space)
        {
            return false;
        }
        // r2 is still valid and can be aborted cleanly.
        if (g_ring.abort(r2) != clio::status::ok)
        {
            return false;
        }
        if (g_ring.peek().data != nullptr || !g_ring.empty())
        {
            return false;
        }

        // Stale reservation held across recover_all() must also be rejected.
        clio::buffer::reservation r3 = g_ring.reserve(32U);
        if (!r3)
        {
            return false;
        }
        const std::uint64_t r3_gen = r3.gen;
        g_ring.recover_all();
        if (g_ring.commit(r3) != clio::status::no_space)
        {
            return false;
        }
        // Post-recover_all() generation must remain strictly greater than r3_gen.
        clio::buffer::reservation r4 = g_ring.reserve(16U);
        if (!r4 || r4.gen <= r3_gen)
        {
            return false;
        }
        if (g_ring.abort(r4) != clio::status::ok)
        {
            return false;
        }
        if (g_ring.peek().data != nullptr || !g_ring.empty())
        {
            return false;
        }
    }

    return !g_ring.corrupt() && g_ring_buf.ok();
}

// Hardware timer ISR callback (executes in real SysTick/timer ISR context).
void isr_timer_expiry(struct k_timer* /*timer*/)
{
    if (!k_is_in_isr())
    {
        g_isr_non_isr_err.fetch_add(1U, std::memory_order_relaxed);
    }

    if (g_isr_phase1_active.load(std::memory_order_acquire))
    {
        const std::uint32_t seq = g_isr_seq.fetch_add(1U, std::memory_order_relaxed) + 1U;
        g_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st = g_logger.emit(k_site_isr, k_prod_isr, seq, 0x15AU);
        if (st == clio::status::ok)
        {
            g_accepted.fetch_add(1U, std::memory_order_relaxed);
            g_isr_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
        return;
    }

    if (g_isr_phase3_active.load(std::memory_order_acquire))
    {
        const std::uint32_t seq = g_isr_seq.fetch_add(1U, std::memory_order_relaxed) + 1U;
        const clio::status st = g_logger.emit(k_site_isr, k_prod_isr, seq, 0x35AU);
        if (st == clio::status::ok)
        {
            g_isr_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
    }
}

void high_producer_entry(void* /*p1*/, void* /*p2*/, void* /*p3*/)
{
    // Phase 1: high-priority structured records with DWT cycle-counter latency measurement.
    for (std::uint32_t seq = 1U; seq <= k_p1_high_ops; ++seq)
    {
        g_attempted.fetch_add(1U, std::memory_order_relaxed);
        g_high_attempted.fetch_add(1U, std::memory_order_relaxed);

        timing_t t0 = timing_counter_get();
        const clio::status st = g_logger.emit(k_site_high, k_prod_high, seq, 0xA1U);
        timing_t t1 = timing_counter_get();
        update_submit_latency(timing_cycles_get(&t0, &t1));

        if (st == clio::status::ok)
        {
            g_accepted.fetch_add(1U, std::memory_order_relaxed);
            g_high_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_dropped.fetch_add(1U, std::memory_order_relaxed);
        }

        if ((seq % 24U) == 0U)
        {
            k_msleep(1);
        }
    }
    g_p1_prods_done.fetch_add(1U, std::memory_order_release);

    // Phase 2: emit high-priority burst while consumer is stalled and low-prio saturated the ring.
    while (!g_p2_high_go.load(std::memory_order_acquire))
    {
        k_msleep(1);
    }
    for (std::uint32_t i = 1U; i <= k_p2_high_burst; ++i)
    {
        const std::uint32_t seq = k_p1_high_ops + i;
        g_attempted.fetch_add(1U, std::memory_order_relaxed);
        g_high_attempted.fetch_add(1U, std::memory_order_relaxed);
        g_p2_high_attempted.fetch_add(1U, std::memory_order_relaxed);

        const clio::status st = g_logger.emit(k_site_high, k_prod_high, seq, 0xA2U);
        if (st == clio::status::ok)
        {
            g_accepted.fetch_add(1U, std::memory_order_relaxed);
            g_high_accepted.fetch_add(1U, std::memory_order_relaxed);
            g_p2_high_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_dropped.fetch_add(1U, std::memory_order_relaxed);
            g_p2_high_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
    }
    g_p2_high_done.store(true, std::memory_order_release);

    record_stack_used(k_worker_stack_size);
}

void norm_producer_entry(void* /*p1*/, void* /*p2*/, void* /*p3*/)
{
    for (std::uint32_t seq = 1U; seq <= k_p1_norm_ops; ++seq)
    {
        g_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st = g_logger.emit(k_site_norm, k_prod_norm, seq, 0xB1U);
        if (st == clio::status::ok)
        {
            g_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_dropped.fetch_add(1U, std::memory_order_relaxed);
        }

        if ((seq % k_p1_abort_every) == 0U)
        {
            clio::buffer::reservation r = g_ring.reserve(24U, false);
            if (r)
            {
                std::memset(r.data, 0xCC, r.size);
                if (g_ring.abort(r) == clio::status::ok)
                {
                    g_aborted.fetch_add(1U, std::memory_order_relaxed);
                }
            }
        }

        if ((seq % 32U) == 0U)
        {
            k_msleep(1);
        }
    }
    g_p1_prods_done.fetch_add(1U, std::memory_order_release);

    record_stack_used(k_worker_stack_size);
}

void low_producer_entry(void* /*p1*/, void* /*p2*/, void* /*p3*/)
{
    // Phase 1: low-priority structured records + periodic aborted reservations.
    for (std::uint32_t seq = 1U; seq <= k_p1_low_ops; ++seq)
    {
        g_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st = g_logger.emit(k_site_low, k_prod_low, seq, 0xC1U);
        if (st == clio::status::ok)
        {
            g_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_dropped.fetch_add(1U, std::memory_order_relaxed);
        }

        if ((seq % k_p1_abort_every) == 0U)
        {
            clio::buffer::reservation r = g_ring.reserve(24U, false);
            if (r)
            {
                std::memset(r.data, 0xDD, r.size);
                if (g_ring.abort(r) == clio::status::ok)
                {
                    g_aborted.fetch_add(1U, std::memory_order_relaxed);
                }
            }
        }

        if ((seq % 32U) == 0U)
        {
            k_msleep(1);
        }
    }
    g_p1_prods_done.fetch_add(1U, std::memory_order_release);

    // Phase 2a: flood the ring while consumer is paused to force low-priority drops.
    while (!g_p2_low_go.load(std::memory_order_acquire))
    {
        k_msleep(1);
    }
    for (std::uint32_t i = 1U; i <= k_p2_low_flood; ++i)
    {
        const std::uint32_t seq = k_p1_low_ops + i;
        g_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st = g_logger.emit(k_site_low, k_prod_low, seq, 0xC2U);
        if (st == clio::status::ok)
        {
            g_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_dropped.fetch_add(1U, std::memory_order_relaxed);
            g_p2_low_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
    }
    g_p2_low_done.store(true, std::memory_order_release);

    // Phase 2b: after consumer drains and recovers, verify low-priority records succeed again.
    while (!g_p2_recovery_go.load(std::memory_order_acquire))
    {
        k_msleep(1);
    }
    for (std::uint32_t i = 1U; i <= k_p2_recovery_ops; ++i)
    {
        const std::uint32_t seq = k_p1_low_ops + k_p2_low_flood + i;
        g_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st = g_logger.emit(k_site_low, k_prod_low, seq, 0xC3U);
        if (st == clio::status::ok)
        {
            g_accepted.fetch_add(1U, std::memory_order_relaxed);
            g_p2_recovery_accepted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
    }
    g_p2_recovery_done.store(true, std::memory_order_release);

    record_stack_used(k_worker_stack_size);
}

void consumer_entry(void* /*p1*/, void* /*p2*/, void* /*p3*/)
{
    std::array<std::uint32_t, k_num_prods> last_seq{};

    while (!g_consumer_stop.load(std::memory_order_acquire))
    {
        if (g_consumer_paused.load(std::memory_order_acquire))
        {
            g_consumer_is_paused.store(true, std::memory_order_release);
            k_msleep(1);
            continue;
        }
        g_consumer_is_paused.store(false, std::memory_order_release);

        const clio::buffer::record_view v = g_ring.peek();
        if (v.data == nullptr)
        {
            k_msleep(1);
            continue;
        }

        clio::wire::parsed_record rec{};
        if (clio::wire::parse_record({v.data, v.size}, rec) != clio::status::ok)
        {
            g_parse_errors.fetch_add(1U, std::memory_order_relaxed);
        }
        else if (rec.h.k == clio::wire::kind::log && rec.h.argc >= 2U)
        {
            clio::wire::reader rdr(rec.args.data, rec.args.size);
            clio::wire::arg_value a0{};
            clio::wire::arg_value a1{};
            if (clio::wire::read_arg(rdr, a0) != clio::status::ok ||
                clio::wire::read_arg(rdr, a1) != clio::status::ok ||
                a0.t != clio::wire::tag::uint || a1.t != clio::wire::tag::uint)
            {
                g_parse_errors.fetch_add(1U, std::memory_order_relaxed);
            }
            else
            {
                const auto prod = static_cast<std::uint32_t>(a0.u);
                const auto seq = static_cast<std::uint32_t>(a1.u);
                if (prod >= k_num_prods || seq <= last_seq[prod])
                {
                    g_order_errors.fetch_add(1U, std::memory_order_relaxed);
                }
                else
                {
                    last_seq[prod] = seq;
                }

                g_delivered.fetch_add(1U, std::memory_order_relaxed);
                if (prod == k_prod_high)
                {
                    g_high_delivered.fetch_add(1U, std::memory_order_relaxed);
                }
                if ((rec.h.flags & clio::wire::f_interrupt) != 0U)
                {
                    g_isr_flag_delivered.fetch_add(1U, std::memory_order_relaxed);
                }
            }
        }
        else
        {
            g_parse_errors.fetch_add(1U, std::memory_order_relaxed);
        }

        g_ring.pop();
    }

    // Final drain before exiting.
    for (;;)
    {
        const clio::buffer::record_view v = g_ring.peek();
        if (v.data == nullptr)
        {
            break;
        }
        clio::wire::parsed_record rec{};
        if (clio::wire::parse_record({v.data, v.size}, rec) == clio::status::ok &&
            rec.h.k == clio::wire::kind::log && rec.h.argc >= 2U)
        {
            clio::wire::reader rdr(rec.args.data, rec.args.size);
            clio::wire::arg_value a0{};
            clio::wire::arg_value a1{};
            if (clio::wire::read_arg(rdr, a0) == clio::status::ok &&
                clio::wire::read_arg(rdr, a1) == clio::status::ok &&
                a0.t == clio::wire::tag::uint && a1.t == clio::wire::tag::uint)
            {
                const auto prod = static_cast<std::uint32_t>(a0.u);
                const auto seq = static_cast<std::uint32_t>(a1.u);
                if (prod >= k_num_prods || seq <= last_seq[prod])
                {
                    g_order_errors.fetch_add(1U, std::memory_order_relaxed);
                }
                else
                {
                    last_seq[prod] = seq;
                }
                g_delivered.fetch_add(1U, std::memory_order_relaxed);
                if (prod == k_prod_high)
                {
                    g_high_delivered.fetch_add(1U, std::memory_order_relaxed);
                }
                if ((rec.h.flags & clio::wire::f_interrupt) != 0U)
                {
                    g_isr_flag_delivered.fetch_add(1U, std::memory_order_relaxed);
                }
            }
            else
            {
                g_parse_errors.fetch_add(1U, std::memory_order_relaxed);
            }
        }
        else
        {
            g_parse_errors.fetch_add(1U, std::memory_order_relaxed);
        }
        g_ring.pop();
    }
}

void flush_stream_sink() noexcept
{
    for (std::uint32_t i = 0U; i < 256U && g_stream_sink.staged_bytes() > 0U; ++i)
    {
        const clio::status st = g_stream_sink.flush();
        if (st == clio::status::ok)
        {
            break;
        }
    }
}

} // namespace

int main()
{
    printk("CLIO_HW_START target=stm32f407 kernel=zephyr\n");

    const struct device* const uart_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
    if (!device_is_ready(uart_dev))
    {
        printk("CLIO_HW_RESULT FAIL reason=uart_not_ready\n");
        return 1;
    }

    timing_init();
    timing_start();

    g_clk = clio::adapters::zephyr::make_clock_source();
    g_ctx = clio::adapters::zephyr::make_context_source();
    g_cs = clio::adapters::zephyr::make_critical_section();

    // Phase 0: verify reservation+commit+abort and generation/stale-token rejection.
    const bool phase0_ok = run_phase0_ring_contract();

    // Re-initialize ring cleanly for Phase 1 & Phase 2 concurrent workload.
    const bool ring_init_ok = (g_ring.init(g_ring_buf.data.data(), k_ring_capacity,
                                           k_ring_priority_reserve, &g_cs) == clio::status::ok);
    const bool logger_init_ok = (g_logger.init(g_ring, &g_clk, &g_ctx) == clio::status::ok);
    g_logger.set_priority_level(clio::level::error);

    if (!ring_init_ok || !logger_init_ok)
    {
        printk("CLIO_HW_RESULT FAIL reason=init_failed\n");
        return 2;
    }

    // Launch consumer (priority 4) and multi-priority producers (high=3, norm=5, low=7).
    // Main thread stays at default priority (0) while coordinating via sleeps.
    k_tid_t consumer_tid = k_thread_create(&g_consumer_thread, g_consumer_stack,
                                           K_THREAD_STACK_SIZEOF(g_consumer_stack), consumer_entry,
                                           nullptr, nullptr, nullptr, 4, 0, K_NO_WAIT);
    k_tid_t high_tid =
        k_thread_create(&g_high_thread, g_high_stack, K_THREAD_STACK_SIZEOF(g_high_stack),
                        high_producer_entry, nullptr, nullptr, nullptr, 3, 0, K_NO_WAIT);
    k_tid_t norm_tid =
        k_thread_create(&g_norm_thread, g_norm_stack, K_THREAD_STACK_SIZEOF(g_norm_stack),
                        norm_producer_entry, nullptr, nullptr, nullptr, 5, 0, K_NO_WAIT);
    k_tid_t low_tid =
        k_thread_create(&g_low_thread, g_low_stack, K_THREAD_STACK_SIZEOF(g_low_stack),
                        low_producer_entry, nullptr, nullptr, nullptr, 7, 0, K_NO_WAIT);

    // Start real hardware timer ISR (1 ms period) during Phase 1.
    k_timer_init(&g_isr_timer, isr_timer_expiry, nullptr);
    g_isr_phase1_active.store(true, std::memory_order_release);
    k_timer_start(&g_isr_timer, K_MSEC(1), K_MSEC(1));

    // Wait for all 3 Phase 1 producer threads to finish.
    while (g_p1_prods_done.load(std::memory_order_acquire) < 3U)
    {
        k_msleep(2);
    }

    // Stop Phase 1 timer ISR and let consumer drain the ring completely.
    g_isr_phase1_active.store(false, std::memory_order_release);
    k_timer_stop(&g_isr_timer);
    k_msleep(3);
    while (!g_ring.empty())
    {
        k_msleep(1);
    }

    const std::uint32_t p1_isr_accepted = g_isr_accepted.load(std::memory_order_acquire);

    // Phase 2: pause consumer -> low-prio saturation -> high-prio reserve survival -> recovery.
    g_consumer_paused.store(true, std::memory_order_release);
    while (!g_consumer_is_paused.load(std::memory_order_acquire))
    {
        k_msleep(1);
    }

    g_p2_low_go.store(true, std::memory_order_release);
    while (!g_p2_low_done.load(std::memory_order_acquire))
    {
        k_msleep(1);
    }

    g_p2_high_go.store(true, std::memory_order_release);
    while (!g_p2_high_done.load(std::memory_order_acquire))
    {
        k_msleep(1);
    }

    // Resume consumer to drain saturated ring.
    g_consumer_paused.store(false, std::memory_order_release);
    while (!g_ring.empty())
    {
        k_msleep(1);
    }

    // Recovery: low-prio producer emits again after drain.
    g_p2_recovery_go.store(true, std::memory_order_release);
    while (!g_p2_recovery_done.load(std::memory_order_acquire))
    {
        k_msleep(1);
    }
    while (!g_ring.empty())
    {
        k_msleep(1);
    }

    // Stop consumer and join all worker threads.
    g_consumer_stop.store(true, std::memory_order_release);
    const bool joins_ok = (k_thread_join(high_tid, K_MSEC(2000)) == 0) &&
                          (k_thread_join(norm_tid, K_MSEC(2000)) == 0) &&
                          (k_thread_join(low_tid, K_MSEC(2000)) == 0) &&
                          (k_thread_join(consumer_tid, K_MSEC(2000)) == 0);

    const clio::buffer::ring_stats rstats = g_ring.stats();

    // Phase 3: emit real binary COBS+CRC32+0x00 Clio frames over physical USART1.
    g_uart_ctx.dev = uart_dev;
    g_uart_ctx.bytes_written = 0U;

    clio::sinks::transport uart_tr{};
    uart_tr.write = &uart_transport_write;
    uart_tr.ready = &uart_transport_ready;
    uart_tr.ctx = &g_uart_ctx;

    clio::sinks::stream_sink_config sink_cfg{};
    sink_cfg.datagram = false;
    sink_cfg.transport_notifies = false;
    sink_cfg.start_connected = true;
    sink_cfg.resync_delimiter = false;
    sink_cfg.max_writes_per_poll = 64U;

    const bool sink_init_ok =
        (g_stream_sink.init(uart_tr, g_staging_buf.data.data(), k_staging_capacity, sink_cfg) ==
         clio::status::ok);

    clio::sinks::dispatcher_config disp_cfg{};
    disp_cfg.clock = &g_clk;
    disp_cfg.emit_loss_records = false;
    const bool disp_init_ok = (g_dispatcher.init(g_ring, disp_cfg) == clio::status::ok);
    const bool attach_ok =
        sink_init_ok && disp_init_ok && (g_dispatcher.attach(g_stream_sink) == clio::status::ok);

    bool phase3_ok = attach_ok;
    if (attach_ok)
    {
        uart_write_raw(uart_dev, "CLIO_BIN_BEGIN\n");

        static constexpr std::uint8_t k_build_id[8] = {'F', 'K', '4', '0', '7', 'Z', 'E', 'P'};
        const clio::clock_domain domains[1] = {g_clk.domain};
        if (clio::log::emit_session(g_logger, {k_build_id, sizeof(k_build_id)}, 0x5432F4070001ULL,
                                    domains, 1U) != clio::status::ok)
        {
            phase3_ok = false;
        }
        std::size_t p3_drained = g_dispatcher.drain(4U);
        flush_stream_sink();

        // Enable timer ISR during Phase 3 at 100 Hz (< 115200 baud wire rate) so binary frames
        // include real ISR records without UART backpressure drops.
        g_isr_phase3_active.store(true, std::memory_order_release);
        k_timer_start(&g_isr_timer, K_MSEC(10), K_MSEC(10));

        for (std::uint32_t i = 1U; i <= k_p3_thread_records; ++i)
        {
            if (g_logger.emit(k_site_stream, i, static_cast<std::int32_t>(-static_cast<int>(i)),
                              "stm32f407-zephyr") != clio::status::ok)
            {
                phase3_ok = false;
            }
            p3_drained += g_dispatcher.drain(16U);
            flush_stream_sink();
            if ((i % 4U) == 0U)
            {
                k_msleep(1);
            }
        }

        g_isr_phase3_active.store(false, std::memory_order_release);
        k_timer_stop(&g_isr_timer);
        k_msleep(2);

        while (!g_ring.empty())
        {
            const std::size_t n = g_dispatcher.drain(32U);
            if (n == 0U)
            {
                break;
            }
            p3_drained += n;
            flush_stream_sink();
        }
        flush_stream_sink();
        if (p3_drained < k_p3_thread_records + 1U)
        {
            phase3_ok = false;
        }

        uart_write_raw(uart_dev, "\nCLIO_BIN_END\n");

        if (g_dispatcher.detach(g_stream_sink) != clio::status::ok)
        {
            phase3_ok = false;
        }
    }

    timing_stop();

    const std::uint32_t attempted = g_attempted.load(std::memory_order_acquire);
    const std::uint32_t accepted = g_accepted.load(std::memory_order_acquire);
    const std::uint32_t delivered = g_delivered.load(std::memory_order_acquire);
    const std::uint32_t dropped = g_dropped.load(std::memory_order_acquire);
    const std::uint32_t aborted = g_aborted.load(std::memory_order_acquire);
    const std::uint32_t isr_records = g_isr_accepted.load(std::memory_order_acquire);
    const std::uint32_t high_prio_attempted = g_high_attempted.load(std::memory_order_acquire);
    const std::uint32_t high_prio_delivered = g_high_delivered.load(std::memory_order_acquire);
    const std::uint32_t sentinels_ok = (g_ring_buf.ok() && g_staging_buf.ok()) ? 1U : 0U;
    const std::uint32_t ring_corrupt = g_ring.corrupt() ? 1U : 0U;
    const std::uint32_t bin_bytes = g_uart_ctx.bytes_written;
    const clio::sinks::sink_stats sstats = g_stream_sink.stats();
    const std::uint32_t bin_frames = sstats.accepted;

    const std::uint32_t samples = g_submit_samples.load(std::memory_order_acquire);
    const std::uint64_t submit_min =
        samples > 0U ? g_submit_min_cyc.load(std::memory_order_acquire) : 0U;
    const std::uint64_t submit_max =
        samples > 0U ? g_submit_max_cyc.load(std::memory_order_acquire) : 0U;
    const std::uint64_t submit_avg =
        samples > 0U ? (g_submit_sum_cyc.load(std::memory_order_acquire) / samples) : 0U;

    std::size_t main_unused = 0U;
    std::size_t stack_main_used = 0U;
    if (k_thread_stack_space_get(k_current_get(), &main_unused) == 0 &&
        main_unused <= CONFIG_MAIN_STACK_SIZE)
    {
        stack_main_used = CONFIG_MAIN_STACK_SIZE - main_unused;
    }
    const std::size_t stack_prod_used = g_prod_stack_used_max.load(std::memory_order_acquire);

    printk("CLIO_HW_METRICS attempted=%u accepted=%u delivered=%u dropped=%u aborted=%u "
           "isr_records=%u high_prio_attempted=%u high_prio_delivered=%u sentinels_ok=%u "
           "ring_corrupt=%u bin_bytes=%u bin_frames=%u\n",
           attempted, accepted, delivered, dropped, aborted, isr_records, high_prio_attempted,
           high_prio_delivered, sentinels_ok, ring_corrupt, bin_bytes, bin_frames);

    printk("CLIO_HW_PERF submit_min_cyc=%llu submit_avg_cyc=%llu submit_max_cyc=%llu "
           "stack_main_used=%u stack_prod_used=%u\n",
           static_cast<unsigned long long>(submit_min), static_cast<unsigned long long>(submit_avg),
           static_cast<unsigned long long>(submit_max), static_cast<unsigned>(stack_main_used),
           static_cast<unsigned>(stack_prod_used));

    const char* fail_reason = nullptr;
    if (!phase0_ok)
    {
        fail_reason = "phase0_ring_contract";
    }
    else if (!joins_ok)
    {
        fail_reason = "thread_join_timeout";
    }
    else if (sentinels_ok != 1U)
    {
        fail_reason = "sentinel_corrupted";
    }
    else if (ring_corrupt != 0U)
    {
        fail_reason = "ring_corrupt";
    }
    else if (g_parse_errors.load(std::memory_order_acquire) != 0U)
    {
        fail_reason = "parse_errors";
    }
    else if (g_order_errors.load(std::memory_order_acquire) != 0U)
    {
        fail_reason = "order_errors";
    }
    else if (g_isr_non_isr_err.load(std::memory_order_acquire) != 0U)
    {
        fail_reason = "timer_not_in_isr";
    }
    else if (attempted != accepted + dropped)
    {
        fail_reason = "accounting_mismatch";
    }
    else if (delivered != accepted)
    {
        fail_reason = "delivered_ne_accepted";
    }
    else if (aborted == 0U || aborted != rstats.aborted)
    {
        fail_reason = "abort_accounting";
    }
    else if (p1_isr_accepted == 0U ||
             g_isr_flag_delivered.load(std::memory_order_acquire) != p1_isr_accepted)
    {
        fail_reason = "isr_records_mismatch";
    }
    else if (attempted < 4000U)
    {
        fail_reason = "wraparound_count_low";
    }
    else if (g_p2_low_dropped.load(std::memory_order_acquire) == 0U)
    {
        fail_reason = "p2_no_saturation";
    }
    else if (g_p2_high_accepted.load(std::memory_order_acquire) !=
                 g_p2_high_attempted.load(std::memory_order_acquire) ||
             g_p2_high_dropped.load(std::memory_order_acquire) != 0U)
    {
        fail_reason = "p2_priority_reserve_failed";
    }
    else if (g_p2_recovery_accepted.load(std::memory_order_acquire) != k_p2_recovery_ops)
    {
        fail_reason = "p2_recovery_failed";
    }
    else if (!phase3_ok || bin_frames < 64U || bin_bytes == 0U || sstats.dropped != 0U ||
             sstats.failed != 0U)
    {
        fail_reason = "phase3_binary_stream";
    }

    if (fail_reason == nullptr)
    {
        printk("CLIO_HW_RESULT PASS\n");
    }
    else
    {
        printk("CLIO_HW_RESULT FAIL reason=%s\n", fail_reason);
    }

    for (;;)
    {
        k_msleep(1000);
    }
}
