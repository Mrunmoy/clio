// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Real Eclipse ThreadX (Linux simulator port) runtime qualification test.
// Links actual ThreadX kernel sources with Clio's real clio/adapters/rtos/threadx.hpp
// and exercises mixed-priority ThreadX threads, a periodic TX_TIMER, a stalled consumer
// with priority reserve, mpsc_ring, logger, trace::hooks, and flight_recorder.

#include "clio/adapters/rtos/threadx.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/flight_recorder/recorder.hpp"
#include "clio/log/logger.hpp"
#include "clio/trace/hooks.hpp"
#include "clio/trace/tracer.hpp"

#include <unistd.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <tx_api.h>

namespace
{

constexpr std::uint32_t k_prod_low0 = 0U;
constexpr std::uint32_t k_prod_low1 = 1U;
constexpr std::uint32_t k_prod_high = 2U;
constexpr std::uint32_t k_prod_timer = 3U;
constexpr std::uint32_t k_num_prods = 4U;

constexpr std::uint32_t k_low_ops = 100U;
constexpr std::uint32_t k_high_ops = 50U;
constexpr std::uint32_t k_p2_low_flood = 400U;
constexpr std::uint32_t k_p2_high_burst = 12U;

constexpr ULONG k_stack_size = 1024UL;
constexpr ULONG k_byte_pool_size = 32768UL;

alignas(8) std::array<std::uint8_t, 16384> g_ring_mem{};
clio::buffer::mpsc_ring g_ring;
clio::clock_source g_clk{};
clio::context_source g_ctx{};
clio::critical_section g_cs{};
clio::log::logger g_logger;

alignas(8) std::array<std::uint8_t, clio::flight_recorder::region_size(8192U)> g_fr_region{};
clio::flight_recorder::recorder g_fr;

TX_BYTE_POOL g_byte_pool;
TX_THREAD g_low0_thread;
TX_THREAD g_low1_thread;
TX_THREAD g_high_thread;
TX_THREAD g_consumer_thread;
TX_TIMER g_periodic_timer;

// Phase 1 accounting.
std::atomic<std::uint32_t> g_p1_attempted{0U};
std::atomic<std::uint32_t> g_p1_emitted{0U};
std::atomic<std::uint32_t> g_p1_dropped{0U};
std::atomic<std::uint32_t> g_p1_timer_emitted{0U};
std::atomic<std::uint32_t> g_p1_fr_appended{0U};
std::atomic<std::uint32_t> g_p1_done_threads{0U};
std::atomic<bool> g_p1_timer_active{true};
std::atomic<std::uint32_t> g_timer_seq{0U};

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

inline std::uint32_t make_id(std::uint32_t prod, std::uint32_t seq) noexcept
{
    return (prod << 16U) | (seq & 0xFFFFU);
}

void low_thread_entry(ULONG prod_arg)
{
    const std::uint32_t prod = static_cast<std::uint32_t>(prod_arg);
    clio::adapters::threadx::on_thread_enter();

    for (std::uint32_t seq = 1U; seq <= k_low_ops; ++seq)
    {
        g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st =
            g_logger.emit_text(0U, clio::level::info, make_id(prod, seq), "tx-low");
        if (st == clio::status::ok)
        {
            g_p1_emitted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_p1_dropped.fetch_add(1U, std::memory_order_relaxed);
        }

        if ((seq % 10U) == 0U)
        {
            std::array<std::uint8_t, 16> fr_bytes{};
            fr_bytes[0] = static_cast<std::uint8_t>(prod);
            fr_bytes[1] = static_cast<std::uint8_t>(seq & 0xFFU);
            if (g_fr.append({fr_bytes.data(), fr_bytes.size()}, clio::level::info) ==
                clio::status::ok)
            {
                g_p1_fr_appended.fetch_add(1U, std::memory_order_relaxed);
            }
            clio::adapters::threadx::on_thread_exit(nullptr, clio::trace::switch_reason::yielded);
            tx_thread_sleep(1);
            clio::adapters::threadx::on_thread_enter();
        }
    }

    g_p1_done_threads.fetch_add(1U, std::memory_order_release);

    if (prod == k_prod_low0)
    {
        while (!g_p2_low_go.load(std::memory_order_acquire))
        {
            tx_thread_sleep(1);
        }
        for (std::uint32_t seq = 1U; seq <= k_p2_low_flood; ++seq)
        {
            g_p2_low_attempted.fetch_add(1U, std::memory_order_relaxed);
            const clio::status st = g_logger.emit_text(
                0U, clio::level::info, make_id(k_prod_low0, k_low_ops + seq), "tx-p2-low");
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
        tx_thread_sleep(100);
    }
}

void high_thread_entry(ULONG /*arg*/)
{
    clio::adapters::threadx::on_thread_enter();

    for (std::uint32_t seq = 1U; seq <= k_high_ops; ++seq)
    {
        g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st =
            g_logger.emit_text(0U, clio::level::error, make_id(k_prod_high, seq), "tx-high");
        if (st == clio::status::ok)
        {
            g_p1_emitted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_p1_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
        if ((seq % 2U) == 0U)
        {
            tx_thread_sleep(1);
        }
    }

    g_p1_done_threads.fetch_add(1U, std::memory_order_release);

    while (!g_p2_high_go.load(std::memory_order_acquire))
    {
        tx_thread_sleep(1);
    }
    for (std::uint32_t seq = 1U; seq <= k_p2_high_burst; ++seq)
    {
        g_p2_high_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st = g_logger.emit_text(
            0U, clio::level::error, make_id(k_prod_high, k_high_ops + seq), "tx-p2-high");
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
        tx_thread_sleep(100);
    }
}

void periodic_timer_cb(ULONG /*arg*/)
{
    if (!g_p1_timer_active.load(std::memory_order_acquire))
    {
        return;
    }
    const std::uint32_t seq = g_timer_seq.fetch_add(1U, std::memory_order_relaxed) + 1U;
    g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
    const clio::status st =
        g_logger.emit_text(0U, clio::level::warning, make_id(k_prod_timer, seq), "tx-tmr");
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

void consumer_thread_entry(ULONG /*arg*/)
{
    std::array<std::uint32_t, k_num_prods> last_seq{};
    std::uint32_t p1_parse_errors = 0U;
    std::uint32_t p1_order_errors = 0U;
    std::uint32_t p1_delivered_log = 0U;
    std::uint32_t p1_delivered_trace = 0U;
    std::uint32_t p1_high_dummy = 0U;

    auto drain_one = [&](std::uint32_t& log_cnt, std::uint32_t& trace_cnt, std::uint32_t& high_cnt,
                         std::uint32_t& parse_err, std::uint32_t& order_err) -> bool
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

    // Phase 1: drain while mixed-priority threads + TX_TIMER run.
    for (;;)
    {
        if (!drain_one(p1_delivered_log, p1_delivered_trace, p1_high_dummy, p1_parse_errors,
                       p1_order_errors))
        {
            if (g_p1_done_threads.load(std::memory_order_acquire) >= 3U)
            {
                g_p1_timer_active.store(false, std::memory_order_release);
                tx_timer_deactivate(&g_periodic_timer);
                tx_thread_sleep(3);
                while (drain_one(p1_delivered_log, p1_delivered_trace, p1_high_dummy,
                                 p1_parse_errors, p1_order_errors))
                {
                }
                break;
            }
            tx_thread_sleep(1);
        }
    }

    // Verify flight_recorder freeze_from_fault and scan integrity.
    g_fr.freeze_from_fault(0x7EA0FACEU);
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
    clio::trace::set_enabled(false);
    g_p2_low_go.store(true, std::memory_order_release);
    while (!g_p2_low_done.load(std::memory_order_acquire))
    {
        tx_thread_sleep(1);
    }
    g_p2_high_go.store(true, std::memory_order_release);
    while (!g_p2_high_done.load(std::memory_order_acquire))
    {
        tx_thread_sleep(1);
    }

    std::uint32_t p2_delivered_log = 0U;
    std::uint32_t p2_delivered_trace = 0U;
    std::uint32_t p2_delivered_high = 0U;
    std::uint32_t p2_parse_errors = 0U;
    std::uint32_t p2_order_errors = 0U;
    while (drain_one(p2_delivered_log, p2_delivered_trace, p2_delivered_high, p2_parse_errors,
                     p2_order_errors))
    {
    }

    const std::uint32_t p1_att = g_p1_attempted.load();
    const std::uint32_t p1_emi = g_p1_emitted.load();
    const std::uint32_t p1_drp = g_p1_dropped.load();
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

    std::printf("p1_attempted=%u\n", p1_att);
    std::printf("p1_emitted=%u\n", p1_emi);
    std::printf("p1_dropped=%u\n", p1_drp);
    std::printf("p1_delivered_log=%u\n", p1_delivered_log);
    std::printf("p1_delivered_trace=%u\n", p1_delivered_trace);
    std::printf("p1_timer_emitted=%u\n", p1_tmr);
    std::printf("p1_fr_records=%u\n", static_cast<unsigned>(fr_summary.records));
    std::printf("p2_low_dropped=%u\n", p2_low_drp);
    std::printf("p2_high_emitted=%u\n", p2_high_emi);
    std::printf("p2_high_delivered=%u\n", p2_delivered_high);
    std::printf("p2_delivered_log=%u\n", p2_delivered_log);

    bool ok = true;
    auto check = [&](bool cond, const char* msg)
    {
        if (!cond)
        {
            std::printf("FAIL: %s\n", msg);
            ok = false;
        }
    };

    check(p1_parse_errors == 0U, "p1_parse_errors == 0");
    check(p1_order_errors == 0U, "p1_order_errors == 0");
    check(p1_att == p1_emi + p1_drp, "p1 attempted == emitted + dropped");
    check(p1_delivered_log == p1_emi, "p1 delivered == emitted");
    check(p1_tmr > 0U, "TX_TIMER fired");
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
        std::printf("THREADX RUNTIME PASS\n");
        std::fflush(stdout);
        _exit(0);
    }
    std::printf("THREADX RUNTIME FAIL\n");
    std::fflush(stdout);
    _exit(1);
}

} // namespace

extern "C" void tx_application_define(void* first_unused_memory)
{
    std::printf("THREADX RUNTIME START\n");
    std::fflush(stdout);

    if (g_ring.init(g_ring_mem.data(), static_cast<std::uint32_t>(g_ring_mem.size()), 2048U) !=
        clio::status::ok)
    {
        std::printf("FAIL: ring.init\n");
        std::fflush(stdout);
        _exit(2);
    }

    g_clk = clio::adapters::threadx::make_clock_source();
    g_ctx = clio::adapters::threadx::make_context_source();
    g_cs = clio::adapters::threadx::make_critical_section();

    if (g_logger.init(g_ring, &g_clk, &g_ctx) != clio::status::ok)
    {
        std::printf("FAIL: logger.init\n");
        std::fflush(stdout);
        _exit(3);
    }
    g_logger.set_priority_level(clio::level::error);

    clio::trace::reset();
    clio::trace::install(&g_logger);
    clio::trace::set_context_source(&g_ctx);
    clio::trace::set_enabled(true);

    clio::flight_recorder::config fr_cfg{};
    fr_cfg.overflow = clio::flight_recorder::policy::drop_newest;
    fr_cfg.boot_id = 0x7EA00001U;
    fr_cfg.nonce = 0x87654321U;
    fr_cfg.cs = &g_cs;
    if (g_fr.format({g_fr_region.data(), g_fr_region.size()}, fr_cfg) != clio::status::ok)
    {
        std::printf("FAIL: flight_recorder.format\n");
        std::fflush(stdout);
        _exit(4);
    }

    char pool_name[] = "clio_pool";
    tx_byte_pool_create(&g_byte_pool, pool_name, first_unused_memory, k_byte_pool_size);

    VOID* stack_low0 = nullptr;
    VOID* stack_low1 = nullptr;
    VOID* stack_high = nullptr;
    VOID* stack_cons = nullptr;
    tx_byte_allocate(&g_byte_pool, &stack_low0, k_stack_size, TX_NO_WAIT);
    tx_byte_allocate(&g_byte_pool, &stack_low1, k_stack_size, TX_NO_WAIT);
    tx_byte_allocate(&g_byte_pool, &stack_high, k_stack_size, TX_NO_WAIT);
    tx_byte_allocate(&g_byte_pool, &stack_cons, k_stack_size, TX_NO_WAIT);

    static char name_low0[] = "low0";
    static char name_low1[] = "low1";
    static char name_high[] = "high";
    static char name_cons[] = "cons";
    static char name_tmr[] = "tmr";

    // ThreadX: lower numeric priority = higher scheduling priority.
    tx_thread_create(&g_low0_thread, name_low0, low_thread_entry, k_prod_low0, stack_low0,
                     k_stack_size, 12, 12, TX_NO_TIME_SLICE, TX_AUTO_START);
    tx_thread_create(&g_low1_thread, name_low1, low_thread_entry, k_prod_low1, stack_low1,
                     k_stack_size, 12, 12, TX_NO_TIME_SLICE, TX_AUTO_START);
    tx_thread_create(&g_high_thread, name_high, high_thread_entry, 0, stack_high, k_stack_size, 4,
                     4, TX_NO_TIME_SLICE, TX_AUTO_START);
    tx_thread_create(&g_consumer_thread, name_cons, consumer_thread_entry, 0, stack_cons,
                     k_stack_size, 8, 8, TX_NO_TIME_SLICE, TX_AUTO_START);

    tx_timer_create(&g_periodic_timer, name_tmr, periodic_timer_cb, 0, 2, 2, TX_AUTO_ACTIVATE);
}

int main()
{
    tx_kernel_enter();
    return 0;
}
