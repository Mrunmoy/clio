// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// RTOS concurrency qualification tests for mpsc_ring, logger, trace::hooks, and flight_recorder.
//
// Exercises:
// 1. Mixed-priority concurrent RTOS tasks + nested ISR preemption with a draining consumer.
// 2. Producer preemption mid-reservation (high-priority task and ISR commit without spinning).
// 3. Stalled consumer (bounded drop-newest + priority_reserve preservation, no deadlock/spinlock).
// 4. Stalled/terminated producer recovery via mpsc_ring::recover_stalled().
// 5. Concurrent multi-task + ISR flight_recorder appends with mid-stream freeze_from_fault().

#include "clio/adapters/rtos/freertos.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/flight_recorder/recorder.hpp"
#include "clio/log/logger.hpp"
#include "clio/trace/hooks.hpp"
#include "clio/trace/tracer.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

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

// Thread-local simulated RTOS execution context with per-thread task id, core id, and ISR state.
struct sim_rtos_context
{
    static inline thread_local std::uint32_t tls_task_id = 0;
    static inline thread_local std::uint8_t tls_core_id = 0;
    static inline thread_local bool tls_in_isr = false;
    static inline thread_local std::uint16_t tls_irq_id = 0;

    static std::uint32_t get_task_id(void* /*ctx*/) noexcept
    {
        return tls_task_id;
    }
    static std::uint8_t get_core_id(void* /*ctx*/) noexcept
    {
        return tls_core_id;
    }
    static bool get_in_isr(void* /*ctx*/) noexcept
    {
        return tls_in_isr;
    }
    static std::uint16_t get_irq_id(void* /*ctx*/) noexcept
    {
        return tls_irq_id;
    }

    static constexpr clio::context_source make() noexcept
    {
        clio::context_source s{};
        s.context_id = &get_task_id;
        s.core_id = &get_core_id;
        s.in_interrupt = &get_in_isr;
        s.interrupt_id = &get_irq_id;
        return s;
    }
};

} // namespace

TEST(RtosConcurrency, MixedPriorityTasksAndNestedIsrPreemption)
{
    trace_guard guard;

    alignas(8) std::array<std::uint8_t, 32768> mem{};
    clio::buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem.data(), static_cast<std::uint32_t>(mem.size()), 4096U),
              clio::status::ok);

    std::atomic<std::uint64_t> mono_clock{1U};
    auto read_clock = [](void* p) noexcept -> std::uint64_t {
        return static_cast<std::atomic<std::uint64_t>*>(p)->fetch_add(1U,
                                                                      std::memory_order_relaxed);
    };
    clio::clock_source clk{};
    clk.read = read_clock;
    clk.ctx = &mono_clock;
    clk.domain.id = 0U;
    clk.domain.kind = clio::clock_kind::monotonic;
    clk.domain.frequency_hz = 1000000U;

    const clio::context_source ctx = sim_rtos_context::make();
    clio::log::logger log;
    ASSERT_EQ(log.init(ring, &clk, &ctx), clio::status::ok);
    log.set_priority_level(clio::level::error);

    clio::trace::install(&log);
    clio::trace::set_context_source(&ctx);

    std::atomic<bool> start{false};
    std::atomic<std::uint32_t> ready_count{0};
    std::atomic<bool> producers_done{false};
    std::atomic<std::uint32_t> low_emitted{0};
    std::atomic<std::uint32_t> high_emitted{0};
    std::atomic<std::uint32_t> isr_emitted{0};

    constexpr std::uint32_t k_ops_per_task = 600U;
    constexpr std::uint32_t k_isr_bursts = 300U;
    constexpr std::uint32_t k_total_threads = 6U; // 3 low + 1 high + 1 nested ISR + 1 consumer

    // 3 low-priority tasks + 1 high-priority task + 1 nested-ISR thread.
    std::vector<std::thread> producers;
    for (std::uint32_t i = 0; i < 3U; ++i)
    {
        producers.emplace_back(
            [&, i]()
            {
                sim_rtos_context::tls_task_id = 100U + i;
                sim_rtos_context::tls_core_id = static_cast<std::uint8_t>(i % 2U);
                sim_rtos_context::tls_in_isr = false;
                ready_count.fetch_add(1U, std::memory_order_release);
                while (!start.load(std::memory_order_acquire))
                {
                    std::this_thread::yield();
                }
                clio::trace::hooks::task_switch_in(sim_rtos_context::tls_task_id);
                for (std::uint32_t n = 0; n < k_ops_per_task; ++n)
                {
                    if (log.emit_text(0, clio::level::info, 0x100U + i, "low-prio") ==
                        clio::status::ok)
                    {
                        low_emitted.fetch_add(1U, std::memory_order_relaxed);
                    }
                    if ((n % 32U) == 0U)
                    {
                        clio::trace::hooks::task_switch_out(sim_rtos_context::tls_task_id,
                                                            clio::trace::switch_reason::preempted);
                        std::this_thread::yield();
                        clio::trace::hooks::task_switch_in(sim_rtos_context::tls_task_id);
                    }
                }
                clio::trace::hooks::task_switch_out(sim_rtos_context::tls_task_id,
                                                    clio::trace::switch_reason::yielded);
            });
    }

    // High-priority RTOS task (uses priority reserve).
    producers.emplace_back(
        [&]()
        {
            sim_rtos_context::tls_task_id = 200U;
            sim_rtos_context::tls_core_id = 0U;
            sim_rtos_context::tls_in_isr = false;
            ready_count.fetch_add(1U, std::memory_order_release);
            while (!start.load(std::memory_order_acquire))
            {
                std::this_thread::yield();
            }
            for (std::uint32_t n = 0; n < k_ops_per_task; ++n)
            {
                if (log.emit_text(0, clio::level::error, 0x200U, "high-prio") == clio::status::ok)
                {
                    high_emitted.fetch_add(1U, std::memory_order_relaxed);
                }
                else
                {
                    // On constrained-vCPU hosts, yield when the priority reserve is temporarily
                    // full (shared with critical ISR bursts) so the consumer thread can drain.
                    std::this_thread::yield();
                }
                if ((n % 32U) == 0U)
                {
                    std::this_thread::yield();
                }
            }
        });

    // Nested ISR preemption simulator on core 1.
    producers.emplace_back(
        [&]()
        {
            sim_rtos_context::tls_task_id = 999U;
            sim_rtos_context::tls_core_id = 1U;
            ready_count.fetch_add(1U, std::memory_order_release);
            while (!start.load(std::memory_order_acquire))
            {
                std::this_thread::yield();
            }
            for (std::uint32_t n = 0; n < k_isr_bursts; ++n)
            {
                sim_rtos_context::tls_in_isr = true;
                sim_rtos_context::tls_irq_id = 10U;
                clio::trace::hooks::isr_enter(10U);

                // Simulate higher-priority nested IRQ 20 preempting IRQ 10.
                sim_rtos_context::tls_irq_id = 20U;
                clio::trace::hooks::isr_enter(20U);
                if (log.emit_text(0, clio::level::critical, 0x300U, "nested-isr") ==
                    clio::status::ok)
                {
                    isr_emitted.fetch_add(1U, std::memory_order_relaxed);
                }
                clio::trace::hooks::isr_exit(20U);

                sim_rtos_context::tls_irq_id = 10U;
                clio::trace::hooks::isr_exit(10U);
                sim_rtos_context::tls_in_isr = false;
                if ((n & 15U) == 0U)
                {
                    std::this_thread::yield();
                }
            }
        });

    // Single consumer draining the ring concurrently.
    std::size_t decoded_total = 0;
    std::size_t decoded_isr_flag = 0;
    std::size_t decoded_trace = 0;
    std::size_t parse_errors = 0;

    std::thread consumer(
        [&]()
        {
            ready_count.fetch_add(1U, std::memory_order_release);
            for (;;)
            {
                auto v = ring.peek();
                if (v.data != nullptr)
                {
                    clio::wire::parsed_record rec{};
                    if (clio::wire::parse_record({v.data, v.size}, rec) != clio::status::ok)
                    {
                        ++parse_errors;
                    }
                    else
                    {
                        ++decoded_total;
                        if ((rec.h.flags & clio::wire::f_interrupt) != 0U)
                        {
                            ++decoded_isr_flag;
                        }
                        if (rec.h.k == clio::wire::kind::trace)
                        {
                            ++decoded_trace;
                        }
                    }
                    ring.pop();
                }
                else if (producers_done.load(std::memory_order_acquire) && ring.empty())
                {
                    break;
                }
                else
                {
                    std::this_thread::yield();
                }
            }
        });

    while (ready_count.load(std::memory_order_acquire) < k_total_threads)
    {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (auto& t : producers)
    {
        t.join();
    }
    producers_done.store(true, std::memory_order_release);
    consumer.join();

    EXPECT_EQ(parse_errors, 0U);
    EXPECT_FALSE(ring.corrupt());
    EXPECT_EQ(decoded_total, static_cast<std::size_t>(ring.stats().committed));
    EXPECT_GT(low_emitted.load(), 0U);
    EXPECT_GT(high_emitted.load(), 0U);
    EXPECT_GT(isr_emitted.load(), 0U);
    EXPECT_GT(decoded_isr_flag, 0U);
    EXPECT_GT(decoded_trace, 0U);
    EXPECT_EQ(clio::trace::hooks::isr_nesting(0U), 0U);
    EXPECT_EQ(clio::trace::hooks::isr_nesting(1U), 0U);
    EXPECT_EQ(clio::trace::stats().isr_unbalanced, 0U);
}

TEST(RtosConcurrency, ProducerPreemptionMidReservationDoesNotSpinOrExposeUncommitted)
{
    alignas(8) std::array<std::uint8_t, 2048> mem{};
    clio::buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem.data(), static_cast<std::uint32_t>(mem.size()), 256U),
              clio::status::ok);

    // Low-priority task reserves a slot and is immediately preempted before committing.
    clio::buffer::reservation low_res = ring.reserve(8U, false);
    ASSERT_TRUE(static_cast<bool>(low_res));

    // While low-priority task is preempted, a high-priority task and nested ISR commit records
    // without blocking or spinning.
    std::atomic<bool> preemptor_ok{false};
    std::thread preemptor(
        [&]()
        {
            const std::uint32_t hi_payload = 0x11223344U;
            const std::uint32_t isr_payload = 0x55667788U;
            const bool ok1 = ring.write(&hi_payload, sizeof(hi_payload), true) == clio::status::ok;
            const bool ok2 =
                ring.write(&isr_payload, sizeof(isr_payload), true) == clio::status::ok;
            preemptor_ok.store(ok1 && ok2, std::memory_order_release);
        });
    preemptor.join();
    ASSERT_TRUE(preemptor_ok.load(std::memory_order_acquire));

    // Consumer must return empty immediately (no spinlock) and never expose uncommitted data.
    const auto t0 = std::chrono::steady_clock::now();
    const clio::buffer::record_view empty_view = ring.peek();
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    EXPECT_EQ(empty_view.data, nullptr);
    EXPECT_LT(elapsed, std::chrono::milliseconds(100));

    // Low-priority task resumes, writes payload, and commits.
    const std::uint64_t low_payload = 0x0102030405060708ULL;
    std::memcpy(low_res.data, &low_payload, sizeof(low_payload));
    ASSERT_EQ(ring.commit(low_res), clio::status::ok);

    // Consumer now observes all three records in exact reservation order.
    auto v1 = ring.peek();
    ASSERT_NE(v1.data, nullptr);
    ASSERT_EQ(v1.size, sizeof(low_payload));
    std::uint64_t got_low = 0;
    std::memcpy(&got_low, v1.data, sizeof(got_low));
    EXPECT_EQ(got_low, low_payload);
    ring.pop();

    auto v2 = ring.peek();
    ASSERT_NE(v2.data, nullptr);
    ASSERT_EQ(v2.size, sizeof(std::uint32_t));
    std::uint32_t got_hi = 0;
    std::memcpy(&got_hi, v2.data, sizeof(got_hi));
    EXPECT_EQ(got_hi, 0x11223344U);
    ring.pop();

    auto v3 = ring.peek();
    ASSERT_NE(v3.data, nullptr);
    ASSERT_EQ(v3.size, sizeof(std::uint32_t));
    std::uint32_t got_isr = 0;
    std::memcpy(&got_isr, v3.data, sizeof(got_isr));
    EXPECT_EQ(got_isr, 0x55667788U);
    ring.pop();

    EXPECT_TRUE(ring.empty());
    EXPECT_FALSE(ring.corrupt());
}

TEST(RtosConcurrency, StalledConsumerDropsCleanlyAndPreservesPriorityReserve)
{
    alignas(8) std::array<std::uint8_t, 512> mem{};
    clio::buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem.data(), static_cast<std::uint32_t>(mem.size()), 128U),
              clio::status::ok);

    // Consumer is completely stalled. Low-priority producer floods the ring; must never block.
    const auto t0 = std::chrono::steady_clock::now();
    std::uint32_t low_ok = 0;
    std::uint32_t low_dropped = 0;
    std::array<std::uint8_t, 24> payload{};
    for (std::uint32_t i = 0; i < 64U; ++i)
    {
        payload[0] = static_cast<std::uint8_t>(i);
        if (ring.write(payload.data(), static_cast<std::uint32_t>(payload.size()), false) ==
            clio::status::ok)
        {
            ++low_ok;
        }
        else
        {
            ++low_dropped;
        }
    }
    EXPECT_GT(low_ok, 0U);
    EXPECT_GT(low_dropped, 0U);

    // High-priority / ISR producer must still be able to write into the 128-byte priority reserve.
    std::uint32_t hi_ok = 0;
    for (std::uint32_t i = 0; i < 16U; ++i)
    {
        payload[0] = static_cast<std::uint8_t>(0x80U + i);
        if (ring.write(payload.data(), static_cast<std::uint32_t>(payload.size()), true) ==
            clio::status::ok)
        {
            ++hi_ok;
        }
    }
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    EXPECT_GT(hi_ok, 0U);
    EXPECT_LT(elapsed, std::chrono::milliseconds(500));

    // Consumer resumes and drains every committed record cleanly.
    std::uint32_t drained = 0;
    for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
    {
        EXPECT_EQ(v.size, payload.size());
        ++drained;
        ring.pop();
    }
    EXPECT_EQ(drained, low_ok + hi_ok);
    EXPECT_EQ(ring.stats().committed, low_ok + hi_ok);
    EXPECT_GT(ring.stats().dropped_no_space, 0U);
    EXPECT_FALSE(ring.corrupt());
}

TEST(RtosConcurrency, StalledProducerRecoveryUnblocksConsumer)
{
    alignas(8) std::array<std::uint8_t, 1024> mem{};
    clio::buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem.data(), static_cast<std::uint32_t>(mem.size())), clio::status::ok);

    // Simulate a task that reserves a slot and is terminated before committing.
    clio::buffer::reservation abandoned = ring.reserve(16U, false);
    ASSERT_TRUE(static_cast<bool>(abandoned));

    // Another task commits a valid record behind the stalled reservation.
    const std::uint32_t marker = 0xCAFEBABEU;
    ASSERT_EQ(ring.write(&marker, sizeof(marker), true), clio::status::ok);

    // Consumer sees head-of-line stalled.
    EXPECT_EQ(ring.peek().data, nullptr);

    // Platform recovers the stalled reservation.
    EXPECT_TRUE(ring.recover_stalled());
    EXPECT_EQ(ring.stats().abandoned, 1U);

    // Late commit from the dead task must fail cleanly.
    EXPECT_EQ(ring.commit(abandoned), clio::status::no_space);

    // Consumer now immediately reads the subsequent valid record.
    auto v = ring.peek();
    ASSERT_NE(v.data, nullptr);
    ASSERT_EQ(v.size, sizeof(marker));
    std::uint32_t got = 0;
    std::memcpy(&got, v.data, sizeof(got));
    EXPECT_EQ(got, marker);
    ring.pop();

    EXPECT_TRUE(ring.empty());
    EXPECT_FALSE(ring.corrupt());
}

TEST(RtosConcurrency, FlightRecorderConcurrentTasksAndFaultFreeze)
{
    alignas(8) std::array<std::uint8_t, clio::flight_recorder::region_size(8192U)> region{};
    const clio::critical_section cs = clio::adapters::freertos::make_critical_section();

    clio::flight_recorder::config cfg{};
    cfg.overflow = clio::flight_recorder::policy::drop_newest;
    cfg.boot_id = 0x1001U;
    cfg.nonce = 0xABCDEF01U;
    cfg.cs = &cs;

    clio::flight_recorder::recorder rec;
    ASSERT_EQ(rec.format({region.data(), region.size()}, cfg), clio::status::ok);

    std::atomic<bool> start{false};
    std::atomic<std::uint32_t> appended{0};
    std::atomic<std::uint32_t> saw_disabled{0};

    std::vector<std::thread> workers;
    for (std::uint32_t t = 0; t < 3U; ++t)
    {
        workers.emplace_back(
            [&, t]()
            {
                clio_mock_freertos::tls_in_isr = (t == 2U) ? pdTRUE : pdFALSE;
                while (!start.load(std::memory_order_acquire))
                {
                    std::this_thread::yield();
                }
                std::array<std::uint8_t, 24> rec_bytes{};
                for (std::uint32_t i = 0;; ++i)
                {
                    rec_bytes[0] = static_cast<std::uint8_t>(t);
                    rec_bytes[1] = static_cast<std::uint8_t>(i & 0xFFU);
                    const clio::status st =
                        rec.append({rec_bytes.data(), rec_bytes.size()}, clio::level::info);
                    if (st == clio::status::ok)
                    {
                        appended.fetch_add(1U, std::memory_order_relaxed);
                    }
                    else if (st == clio::status::disabled)
                    {
                        saw_disabled.fetch_add(1U, std::memory_order_relaxed);
                        break;
                    }
                    else
                    {
                        std::this_thread::yield();
                    }
                }
                clio_mock_freertos::tls_in_isr = pdFALSE;
            });
    }

    // Fault-ISR thread triggers freeze_from_fault mid-stream.
    std::thread fault_isr(
        [&]()
        {
            clio_mock_freertos::tls_in_isr = pdTRUE;
            while (!start.load(std::memory_order_acquire))
            {
                std::this_thread::yield();
            }
            while (appended.load(std::memory_order_relaxed) < 20U)
            {
                std::this_thread::yield();
            }
            rec.freeze_from_fault(0xDEAD0001U);
            clio_mock_freertos::tls_in_isr = pdFALSE;
        });

    start.store(true, std::memory_order_release);
    fault_isr.join();
    for (auto& w : workers)
    {
        w.join();
    }

    EXPECT_TRUE(rec.frozen());
    EXPECT_GT(appended.load(), 0U);
    EXPECT_EQ(saw_disabled.load(), 3U);

    // Decode the frozen flight recorder image and verify zero corruption.
    clio::flight_recorder::region_info info{};
    ASSERT_EQ(clio::flight_recorder::parse_region({region.data(), region.size()}, info),
              clio::status::ok);
    EXPECT_EQ(info.control.freeze_cause, clio::flight_recorder::trigger_reason::fault);

    std::array<clio::flight_recorder::record_ref, 512> refs{};
    clio::flight_recorder::scan_summary summary{};
    ASSERT_EQ(clio::flight_recorder::scan_records({region.data(), region.size()}, info, refs.data(),
                                                  refs.size(), summary),
              clio::status::ok);
    EXPECT_EQ(summary.corrupt, 0U);
    EXPECT_EQ(summary.records, static_cast<std::size_t>(appended.load()));
}
