// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 06: Backpressure, overflow, exact drop accounting (`take_stats()`), and automatic loss
// record emission through `clio::sinks::dispatcher`.

#include "clio/buffer/ring.hpp"
#include "clio/core/clock.hpp"
#include "clio/core/wire.hpp"
#include "clio/log.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>

namespace
{

alignas(8) std::uint8_t g_ring_mem[512];
std::atomic<std::uint64_t> g_ticks{0};

std::uint64_t read_clock(void*) noexcept
{
    return g_ticks.fetch_add(10, std::memory_order_relaxed);
}

const clio::clock_source k_clock{
    &read_clock,
    nullptr,
    clio::clock_domain{0, clio::clock_kind::monotonic, clio::sync_state::unsynchronised, 64,
                       1000000, 0},
};

std::uint32_t next_seq(void* ctx) noexcept
{
    return static_cast<clio::log::logger*>(ctx)->next_sequence();
}

struct loss_collector_ctx
{
    clio::log::logger* logger = nullptr;
    std::uint32_t cumulative_dropped = 0;
    std::uint32_t cumulative_truncated = 0;
};

void collect_logger_loss(void* ctx, clio::sinks::loss_snapshot& io) noexcept
{
    auto* c = static_cast<loss_collector_ctx*>(ctx);
    const clio::log::logger_stats delta = c->logger->take_stats();
    c->cumulative_dropped += static_cast<std::uint32_t>(delta.dropped);
    c->cumulative_truncated += static_cast<std::uint32_t>(delta.truncated);
    io[clio::sinks::loss_counter::logger_dropped] += c->cumulative_dropped;
    io[clio::sinks::loss_counter::truncated] += c->cumulative_truncated;
}

struct record_tally
{
    std::uint32_t log_records = 0;
    std::uint32_t loss_records = 0;
    bool backpressure_active = false;
};

clio::status observe_record(void* ctx, const clio::wire::parsed_record& rec,
                            clio::bytes_view) noexcept
{
    auto* t = static_cast<record_tally*>(ctx);
    if (rec.h.k == clio::wire::kind::loss)
    {
        ++t->loss_records;
        return clio::status::ok;
    }
    if (t->backpressure_active)
    {
        return clio::status::no_space;
    }
    ++t->log_records;
    return clio::status::ok;
}

} // namespace

int main()
{
    clio::buffer::mpsc_ring ring;
    if (!clio::ok(ring.init(g_ring_mem, sizeof g_ring_mem)))
    {
        return 1;
    }

    clio::log::logger logger;
    if (!clio::ok(logger.init(ring, &k_clock)))
    {
        return 1;
    }
    clio::log::install(&logger);

    loss_collector_ctx collector{&logger, 0U, 0U};

    clio::sinks::dispatcher_config dcfg{};
    dcfg.clock = &k_clock;
    dcfg.emit_loss_records = true;
    dcfg.loss_interval = 0;
    dcfg.next_sequence = &next_seq;
    dcfg.sequence_ctx = &logger;
    dcfg.collect_loss = &collect_logger_loss;
    dcfg.collect_ctx = &collector;

    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring, dcfg)))
    {
        return 1;
    }

    record_tally tally{};
    clio::sinks::callback_sink sink(&observe_record, &tally);
    if (!clio::ok(dispatch.attach(sink)))
    {
        return 1;
    }

    // Burst 1: Overflow the 512-byte ring without draining (drop-newest policy).
    for (std::uint32_t i = 0; i < 40U; ++i)
    {
        CLIO_INFO("burst1 record {} payload {}", i, i * 17U);
    }

    // Drain burst 1: dispatcher collects ring + logger loss and emits a loss record.
    while (dispatch.drain(32U) != 0U)
    {
    }

    // Burst 2: Simulate downstream sink backpressure (sink returns no_space).
    tally.backpressure_active = true;
    for (std::uint32_t i = 0; i < 6U; ++i)
    {
        CLIO_WARNING("burst2 backpressured record {}", i);
    }
    while (dispatch.drain(32U) != 0U)
    {
    }
    tally.backpressure_active = false;

    // Emit final loss record explicitly and flush.
    const clio::status loss_st = dispatch.emit_loss_now();
    if (!clio::ok(loss_st) && loss_st != clio::status::not_found)
    {
        return 1;
    }
    if (!clio::ok(dispatch.flush()))
    {
        return 1;
    }

    // Verify take_stats() returns only the delta since the previous drain.
    const clio::log::logger_stats post_delta = logger.take_stats();
    const clio::sinks::loss_snapshot loss = dispatch.loss();
    const clio::sinks::dispatcher_stats ds = dispatch.stats();

    std::printf("Summary: ring_no_space=%u logger_dropped=%u sink_dropped=%u loss_records=%u "
                "delivered=%u post_delta_dropped=%u\n",
                loss[clio::sinks::loss_counter::ring_no_space], collector.cumulative_dropped,
                loss[clio::sinks::loss_counter::sink_dropped], tally.loss_records, ds.delivered,
                static_cast<unsigned>(post_delta.dropped));

    clio::log::install(nullptr);
    return (loss[clio::sinks::loss_counter::ring_no_space] > 0U &&
            collector.cumulative_dropped == loss[clio::sinks::loss_counter::ring_no_space] &&
            loss[clio::sinks::loss_counter::sink_dropped] == 6U && tally.loss_records > 0U &&
            post_delta.dropped == 0U)
               ? 0
               : 1;
}
