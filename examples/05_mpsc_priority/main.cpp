// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 05: Multi-producer MPSC buffering and priority reservation.
// Phase 1: Demonstrates that low-priority INFO records cannot consume the ring's priority reserve,
//          leaving guaranteed space for ERROR/CRITICAL records under overload.
// Phase 2: Demonstrates concurrent lock-free multi-producer threads feeding a single consumer.

#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <thread>

namespace
{

alignas(8) std::uint8_t g_ring_mem[1024];

struct level_counts
{
    std::uint32_t info = 0;
    std::uint32_t high_priority = 0;
};

clio::status count_by_level(void* ctx, const clio::wire::parsed_record& rec,
                            clio::bytes_view) noexcept
{
    auto* counts = static_cast<level_counts*>(ctx);
    if (rec.h.lvl >= CLIO_LEVEL_ERROR)
    {
        ++counts->high_priority;
    }
    else
    {
        ++counts->info;
    }
    return clio::status::ok;
}

} // namespace

int main()
{
    clio::buffer::mpsc_ring ring;
    // Reserve 256 bytes out of 1024 bytes exclusively for ERROR and above.
    constexpr std::uint32_t k_priority_reserve = 256U;
    if (!clio::ok(ring.init(g_ring_mem, sizeof g_ring_mem, k_priority_reserve)))
    {
        std::fprintf(stderr, "ring.init failed\n");
        return 1;
    }

    clio::log::logger logger;
    if (!clio::ok(logger.init(ring)))
    {
        std::fprintf(stderr, "logger.init failed\n");
        return 1;
    }
    logger.set_priority_level(clio::level::error);
    clio::log::install(&logger);

    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring)))
    {
        return 1;
    }

    level_counts counts{};
    clio::sinks::callback_sink counter(&count_by_level, &counts);
    if (!clio::ok(dispatch.attach(counter)))
    {
        return 1;
    }

    // Phase 1: Fill the non-priority portion of the ring with INFO records while not draining.
    for (std::uint32_t i = 0; i < 64U; ++i)
    {
        CLIO_INFO("low-priority telemetry sample {}", i);
    }
    const clio::log::logger_stats after_flood = logger.stats();

    // Now emit high-priority ERROR/CRITICAL records: they succeed using the reserved headroom.
    CLIO_ERROR("over-temperature threshold exceeded on rail {}", 2U);
    CLIO_CRITICAL("power stage fault code {}", 0x5AU);
    const clio::log::logger_stats after_priority = logger.stats();

    while (dispatch.drain(64U) != 0U)
    {
    }

    const std::uint32_t priority_phase1 = counts.high_priority;
    const std::uint32_t dropped_phase1 = after_flood.dropped;
    const std::uint32_t priority_dropped_phase1 = after_priority.priority_dropped;

    // Phase 2: Concurrent multi-producer MPSC stress with 4 producer threads + 1 consumer thread.
    constexpr std::uint32_t k_threads = 4U;
    constexpr std::uint32_t k_per_thread = 100U;
    std::atomic<bool> producers_done{false};

    std::thread consumer(
        [&]()
        {
            while (!producers_done.load(std::memory_order_acquire) || dispatch.drain(32U) != 0U)
            {
                (void)dispatch.drain(32U);
                std::this_thread::yield();
            }
        });

    std::thread producers[k_threads];
    for (std::uint32_t t = 0; t < k_threads; ++t)
    {
        producers[t] = std::thread(
            [t]()
            {
                for (std::uint32_t i = 0; i < k_per_thread; ++i)
                {
                    if ((i % 25U) == 0U)
                    {
                        CLIO_ERROR("worker {} fault event {}", t, i);
                    }
                    else
                    {
                        CLIO_INFO("worker {} sample {}", t, i);
                    }
                }
            });
    }

    for (std::uint32_t t = 0; t < k_threads; ++t)
    {
        producers[t].join();
    }
    producers_done.store(true, std::memory_order_release);
    consumer.join();

    while (dispatch.drain(64U) != 0U)
    {
    }
    if (!clio::ok(dispatch.flush()))
    {
        return 1;
    }

    const clio::buffer::ring_stats rs = ring.stats();
    std::printf("Phase 1: flood_dropped=%u priority_delivered=%u priority_dropped=%u\n",
                static_cast<unsigned>(dropped_phase1), priority_phase1,
                static_cast<unsigned>(priority_dropped_phase1));
    std::printf("Total: info=%u high_priority=%u ring_committed=%u high_water=%u\n", counts.info,
                counts.high_priority, rs.committed, rs.high_water);

    clio::log::install(nullptr);
    return (dropped_phase1 > 0U && priority_phase1 == 2U && priority_dropped_phase1 == 0U &&
            counts.high_priority >= 2U)
               ? 0
               : 1;
}
