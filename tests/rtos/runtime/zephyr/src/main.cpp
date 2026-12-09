// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Real Zephyr RTOS runtime qualification test (qemu_cortex_m3).
// Links the actual Zephyr kernel with Clio's real clio/adapters/rtos/zephyr.hpp
// and exercises mixed-priority Zephyr threads, a periodic k_timer (firing in real
// ISR context where k_is_in_isr() == true), a stalled consumer with priority reserve,
// mpsc_ring, logger, trace::hooks, and flight_recorder.

#include "clio/adapters/rtos/zephyr.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/flight_recorder/recorder.hpp"
#include "clio/log/logger.hpp"
#include "clio/trace/hooks.hpp"
#include "clio/trace/tracer.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

namespace
{

constexpr std::uint32_t k_prod_low0 = 0U;
constexpr std::uint32_t k_prod_low1 = 1U;
constexpr std::uint32_t k_prod_high = 2U;
constexpr std::uint32_t k_prod_timer_isr = 3U;
constexpr std::uint32_t k_num_prods = 4U;

constexpr std::uint32_t k_low_ops = 80U;
constexpr std::uint32_t k_high_ops = 40U;
constexpr std::uint32_t k_p2_low_flood = 260U;
constexpr std::uint32_t k_p2_high_burst = 8U;

// Sized cleanly for qemu_cortex_m3 (lm3s6965: 64 KB SRAM).
alignas(8) std::array<std::uint8_t, 8192> g_ring_mem{};
clio::buffer::mpsc_ring g_ring;
clio::clock_source g_clk{};
clio::context_source g_ctx{};
clio::critical_section g_cs{};
clio::log::logger g_logger;

alignas(8) std::array<std::uint8_t, clio::flight_recorder::region_size(4096U)> g_fr_region{};
clio::flight_recorder::recorder g_fr;

K_THREAD_STACK_DEFINE(g_low0_stack, 1536);
K_THREAD_STACK_DEFINE(g_low1_stack, 1536);
K_THREAD_STACK_DEFINE(g_high_stack, 1536);
struct k_thread g_low0_thread;
struct k_thread g_low1_thread;
struct k_thread g_high_thread;
struct k_timer g_periodic_timer;

// Phase 1 accounting.
std::atomic<std::uint32_t> g_p1_attempted{0U};
std::atomic<std::uint32_t> g_p1_emitted{0U};
std::atomic<std::uint32_t> g_p1_dropped{0U};
std::atomic<std::uint32_t> g_p1_timer_isr_emitted{0U};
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

[[noreturn]] void qemu_exit(int code) noexcept
{
#if defined(__arm__)
    static std::uint32_t block[2];
    block[0] = 0x20026U; // ADP_Stopped_ApplicationExit
    block[1] = static_cast<std::uint32_t>(code);
    register std::uint32_t r0 __asm("r0") = 0x20U; // SYS_EXIT_EXTENDED
    register std::uint32_t* r1 __asm("r1") = block;
    __asm volatile("bkpt 0xAB" : : "r"(r0), "r"(r1) : "memory");
#endif
    (void)code;
    for (;;)
    {
        k_sleep(K_MSEC(100));
    }
}

void low_thread_entry(void* p1, void* /*p2*/, void* /*p3*/)
{
    const std::uint32_t prod = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p1));
    clio::adapters::zephyr::on_thread_switched_in();

    for (std::uint32_t seq = 1U; seq <= k_low_ops; ++seq)
    {
        g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st =
            g_logger.emit_text(0U, clio::level::info, make_id(prod, seq), "zp-low");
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
            clio::adapters::zephyr::on_thread_switched_out(clio::trace::switch_reason::yielded);
            k_sleep(K_MSEC(1));
            clio::adapters::zephyr::on_thread_switched_in();
        }
    }

    g_p1_done_threads.fetch_add(1U, std::memory_order_release);

    if (prod == k_prod_low0)
    {
        while (!g_p2_low_go.load(std::memory_order_acquire))
        {
            k_sleep(K_MSEC(1));
        }
        for (std::uint32_t seq = 1U; seq <= k_p2_low_flood; ++seq)
        {
            g_p2_low_attempted.fetch_add(1U, std::memory_order_relaxed);
            const clio::status st = g_logger.emit_text(
                0U, clio::level::info, make_id(k_prod_low0, k_low_ops + seq), "zp-p2-low");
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
}

void high_thread_entry(void* /*p1*/, void* /*p2*/, void* /*p3*/)
{
    clio::adapters::zephyr::on_thread_switched_in();

    for (std::uint32_t seq = 1U; seq <= k_high_ops; ++seq)
    {
        g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st =
            g_logger.emit_text(0U, clio::level::error, make_id(k_prod_high, seq), "zp-high");
        if (st == clio::status::ok)
        {
            g_p1_emitted.fetch_add(1U, std::memory_order_relaxed);
        }
        else
        {
            g_p1_dropped.fetch_add(1U, std::memory_order_relaxed);
        }
        k_sleep(K_MSEC(1));
    }

    g_p1_done_threads.fetch_add(1U, std::memory_order_release);

    while (!g_p2_high_go.load(std::memory_order_acquire))
    {
        k_sleep(K_MSEC(1));
    }
    for (std::uint32_t seq = 1U; seq <= k_p2_high_burst; ++seq)
    {
        g_p2_high_attempted.fetch_add(1U, std::memory_order_relaxed);
        const clio::status st = g_logger.emit_text(
            0U, clio::level::error, make_id(k_prod_high, k_high_ops + seq), "zp-p2-high");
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
}

// Zephyr k_timer expiry callback executes in real hardware timer ISR context (k_is_in_isr() ==
// true).
void periodic_timer_expiry(struct k_timer* /*timer*/)
{
    if (!g_p1_timer_active.load(std::memory_order_acquire))
    {
        return;
    }
    clio::adapters::zephyr::on_isr_enter(15U);
    const std::uint32_t seq = g_timer_seq.fetch_add(1U, std::memory_order_relaxed) + 1U;
    g_p1_attempted.fetch_add(1U, std::memory_order_relaxed);
    const clio::status st =
        g_logger.emit_text(0U, clio::level::critical, make_id(k_prod_timer_isr, seq), "zp-tmr-isr");
    if (st == clio::status::ok)
    {
        g_p1_emitted.fetch_add(1U, std::memory_order_relaxed);
        g_p1_timer_isr_emitted.fetch_add(1U, std::memory_order_relaxed);
    }
    else
    {
        g_p1_dropped.fetch_add(1U, std::memory_order_relaxed);
    }
    clio::trace::hooks::timer_expire(1U);

    std::array<std::uint8_t, 16> fr_bytes{};
    fr_bytes[0] = static_cast<std::uint8_t>(k_prod_timer_isr);
    fr_bytes[1] = static_cast<std::uint8_t>(seq & 0xFFU);
    if (g_fr.append({fr_bytes.data(), fr_bytes.size()}, clio::level::critical) == clio::status::ok)
    {
        g_p1_fr_appended.fetch_add(1U, std::memory_order_relaxed);
    }
    clio::adapters::zephyr::on_isr_exit(15U);
}

} // namespace

int main()
{
    printk("ZEPHYR RUNTIME START\n");

    if (g_ring.init(g_ring_mem.data(), static_cast<std::uint32_t>(g_ring_mem.size()), 1024U) !=
        clio::status::ok)
    {
        printk("FAIL: ring.init\n");
        qemu_exit(2);
    }

    g_clk = clio::adapters::zephyr::make_clock_source();
    g_ctx = clio::adapters::zephyr::make_context_source();
    g_cs = clio::adapters::zephyr::make_critical_section();

    if (g_logger.init(g_ring, &g_clk, &g_ctx) != clio::status::ok)
    {
        printk("FAIL: logger.init\n");
        qemu_exit(3);
    }
    g_logger.set_priority_level(clio::level::error);

    clio::trace::reset();
    clio::trace::install(&g_logger);
    clio::trace::set_context_source(&g_ctx);
    clio::trace::set_enabled(true);

    clio::flight_recorder::config fr_cfg{};
    fr_cfg.overflow = clio::flight_recorder::policy::drop_newest;
    fr_cfg.boot_id = 0x2E900001U;
    fr_cfg.nonce = 0xCAFEBABEU;
    fr_cfg.cs = &g_cs;
    if (g_fr.format({g_fr_region.data(), g_fr_region.size()}, fr_cfg) != clio::status::ok)
    {
        printk("FAIL: flight_recorder.format\n");
        qemu_exit(4);
    }

    // Main thread acts as consumer at priority 5.
    // Lower numeric priority = higher preemptive priority in Zephyr.
    k_thread_priority_set(k_current_get(), 5);

    k_thread_create(&g_low0_thread, g_low0_stack, K_THREAD_STACK_SIZEOF(g_low0_stack),
                    low_thread_entry,
                    reinterpret_cast<void*>(static_cast<std::uintptr_t>(k_prod_low0)), nullptr,
                    nullptr, 7, 0, K_NO_WAIT);
    k_thread_create(&g_low1_thread, g_low1_stack, K_THREAD_STACK_SIZEOF(g_low1_stack),
                    low_thread_entry,
                    reinterpret_cast<void*>(static_cast<std::uintptr_t>(k_prod_low1)), nullptr,
                    nullptr, 7, 0, K_NO_WAIT);
    k_thread_create(&g_high_thread, g_high_stack, K_THREAD_STACK_SIZEOF(g_high_stack),
                    high_thread_entry, nullptr, nullptr, nullptr, 3, 0, K_NO_WAIT);

    k_timer_init(&g_periodic_timer, periodic_timer_expiry, nullptr);
    k_timer_start(&g_periodic_timer, K_MSEC(2), K_MSEC(2));

    std::array<std::uint32_t, k_num_prods> last_seq{};
    std::uint32_t p1_parse_errors = 0U;
    std::uint32_t p1_order_errors = 0U;
    std::uint32_t p1_delivered_log = 0U;
    std::uint32_t p1_delivered_trace = 0U;
    std::uint32_t p1_delivered_isr_flag = 0U;
    std::uint32_t p1_high_dummy = 0U;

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

    // Phase 1: drain while mixed-priority threads + k_timer ISR run.
    for (;;)
    {
        if (!drain_one(p1_delivered_log, p1_delivered_trace, p1_delivered_isr_flag, p1_high_dummy,
                       p1_parse_errors, p1_order_errors))
        {
            if (g_p1_done_threads.load(std::memory_order_acquire) >= 3U)
            {
                g_p1_timer_active.store(false, std::memory_order_release);
                k_timer_stop(&g_periodic_timer);
                k_sleep(K_MSEC(3));
                while (drain_one(p1_delivered_log, p1_delivered_trace, p1_delivered_isr_flag,
                                 p1_high_dummy, p1_parse_errors, p1_order_errors))
                {
                }
                break;
            }
            k_sleep(K_MSEC(1));
        }
    }

    // Verify flight_recorder freeze_from_fault and scan integrity.
    g_fr.freeze_from_fault(0x2E90FACEU);
    clio::flight_recorder::region_info fr_info{};
    const bool fr_parsed =
        (clio::flight_recorder::parse_region({g_fr_region.data(), g_fr_region.size()}, fr_info) ==
         clio::status::ok);
    static std::array<clio::flight_recorder::record_ref, 256> fr_refs{};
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
        k_sleep(K_MSEC(1));
    }
    g_p2_high_go.store(true, std::memory_order_release);
    while (!g_p2_high_done.load(std::memory_order_acquire))
    {
        k_sleep(K_MSEC(1));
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
    const std::uint32_t p1_isr = g_p1_timer_isr_emitted.load();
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

    printk("p1_attempted=%u\n", p1_att);
    printk("p1_emitted=%u\n", p1_emi);
    printk("p1_dropped=%u\n", p1_drp);
    printk("p1_delivered_log=%u\n", p1_delivered_log);
    printk("p1_delivered_trace=%u\n", p1_delivered_trace);
    printk("p1_delivered_isr_flag=%u\n", p1_delivered_isr_flag);
    printk("p1_fr_records=%u\n", static_cast<unsigned>(fr_summary.records));
    printk("p2_low_dropped=%u\n", p2_low_drp);
    printk("p2_high_emitted=%u\n", p2_high_emi);
    printk("p2_high_delivered=%u\n", p2_delivered_high);
    printk("p2_delivered_log=%u\n", p2_delivered_log);

    bool ok = true;
    auto check = [&](bool cond, const char* msg)
    {
        if (!cond)
        {
            printk("FAIL: %s\n", msg);
            ok = false;
        }
    };

    check(p1_parse_errors == 0U, "p1_parse_errors == 0");
    check(p1_order_errors == 0U, "p1_order_errors == 0");
    check(p1_att == p1_emi + p1_drp, "p1 attempted == emitted + dropped");
    check(p1_delivered_log == p1_emi, "p1 delivered == emitted");
    check(p1_isr > 0U && p1_delivered_isr_flag == p1_isr, "k_timer real ISR f_interrupt records");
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
        printk("ZEPHYR RUNTIME PASS\n");
        qemu_exit(0);
    }
    printk("ZEPHYR RUNTIME FAIL\n");
    qemu_exit(1);
}
