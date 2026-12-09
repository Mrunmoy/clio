// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 09: Binary tracing spans/events + W3C `traceparent`/`tracestate` propagation +
// Perfetto JSON and CTF host export workflow.

#include "clio/buffer/ring.hpp"
#include "clio/core/clock.hpp"
#include "clio/distributed.hpp"
#include "clio/distributed/w3c.hpp"
#include "clio/log.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/trace.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{

alignas(8) std::uint8_t g_ring_mem[8192];
alignas(8) std::uint8_t g_capture_mem[8192];
std::atomic<std::uint64_t> g_ticks{10000};

std::uint64_t read_clock(void*) noexcept
{
    return g_ticks.fetch_add(500, std::memory_order_relaxed);
}

const clio::clock_source k_clock{
    &read_clock,
    nullptr,
    clio::clock_domain{0, clio::clock_kind::monotonic, clio::sync_state::unsynchronised, 64,
                       1000000, 0},
};

std::uint32_t current_context(void*) noexcept
{
    return 1U;
}

const clio::context_source k_context{&current_context, nullptr, nullptr, nullptr};

// Deterministic PRNG for example reproducibility (in production use a hardware TRNG / getrandom).
struct example_rng
{
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;

    static clio::status fill(void* ctx, std::uint8_t* dst, std::size_t n) noexcept
    {
        auto* r = static_cast<example_rng*>(ctx);
        for (std::size_t i = 0; i < n; ++i)
        {
            r->state = r->state * 6364136223846793005ULL + 1442695040888963407ULL;
            dst[i] = static_cast<std::uint8_t>(r->state >> 56U);
        }
        return clio::status::ok;
    }
};

} // namespace

int main(int argc, char** argv)
{
    clio::buffer::mpsc_ring ring;
    if (!clio::ok(ring.init(g_ring_mem, sizeof g_ring_mem)))
    {
        return 1;
    }

    clio::log::logger logger;
    if (!clio::ok(logger.init(ring, &k_clock, &k_context)))
    {
        return 1;
    }
    clio::log::install(&logger);

    clio::trace::reset();
    clio::trace::install(&logger);
    clio::trace::set_context_source(&k_context);
    clio::trace::set_enabled(true);

    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring)))
    {
        return 1;
    }
    clio::sinks::memory_sink capture_sink;
    if (!clio::ok(capture_sink.init(g_capture_mem, sizeof g_capture_mem)))
    {
        return 1;
    }
    if (!clio::ok(dispatch.attach(capture_sink)))
    {
        return 1;
    }

    const std::uint8_t build_id[8] = {0xC1, 0x10, 0x00, 0x09, 0x20, 0x26, 0x00, 0x09};
    if (!clio::ok(
            clio::log::emit_session(logger, {build_id, sizeof build_id}, 9U, &k_clock.domain, 1U)))
    {
        return 1;
    }

    // 1. Local binary tracing: nested synchronous scopes, instant, counter, and async span.
    {
        CLIO_TRACE_SCOPE("gateway_request");
        CLIO_TRACE_INSTANT("frame_decoded", 128U);
        CLIO_TRACE_COUNTER("rx_queue_depth", 3U);

        const std::uint32_t dma_id = clio::trace::next_correlation_id();
        CLIO_TRACE_ASYNC_BEGIN("spi_dma", dma_id);
        {
            CLIO_TRACE_SCOPE("crc_verify");
            CLIO_INFO("Verified request payload");
        }
        CLIO_TRACE_ASYNC_END("spi_dma", dma_id);
        CLIO_TRACE_COUNTER("rx_queue_depth", 2U);
    }

    // 2. Distributed W3C trace context: start root -> format traceparent/tracestate -> parse ->
    //    start child span -> emit distributed span records.
    example_rng rng_state{};
    const clio::distributed::random_source rng{&example_rng::fill, &rng_state};

    clio::distributed::span_context root{};
    if (!clio::ok(clio::distributed::start_root(rng, true, root)))
    {
        return 1;
    }
    CLIO_DISTRIBUTED_SPAN("edge_ingress", root);

    char tp_buf[64]{};
    const std::size_t tp_len = clio::distributed::format_traceparent(root, tp_buf, sizeof tp_buf);
    if (tp_len != clio::distributed::k_traceparent_len)
    {
        return 1;
    }

    clio::distributed::tracestate ts;
    if (!clio::ok(ts.set("clio", "edge0")))
    {
        return 1;
    }
    char ts_buf[128]{};
    const std::size_t ts_len = ts.format(ts_buf, sizeof ts_buf);
    if (ts_len == 0U)
    {
        return 1;
    }

    // Downstream service parses incoming W3C headers and creates a child span.
    clio::distributed::traceparent parsed_tp{};
    if (!clio::ok(clio::distributed::parse_traceparent(tp_buf, parsed_tp)))
    {
        return 1;
    }
    const clio::distributed::span_context remote_parent =
        clio::distributed::to_remote_context(parsed_tp);
    clio::distributed::span_context child{};
    if (!clio::ok(clio::distributed::start_child(rng, remote_parent, child)))
    {
        return 1;
    }
    CLIO_DISTRIBUTED_SPAN("worker_handle", child);

    while (dispatch.drain(64U) != 0U)
    {
    }
    if (!clio::ok(dispatch.flush()))
    {
        return 1;
    }

    if (argc > 1)
    {
        std::FILE* fp = std::fopen(argv[1], "wb");
        if (fp == nullptr)
        {
            return 1;
        }
        const char magic[8] = {'C', 'L', 'I', 'O', 'C', 'A', 'P', '1'};
        if (std::fwrite(magic, 1, sizeof magic, fp) != sizeof magic)
        {
            std::fclose(fp);
            return 1;
        }
        std::uint8_t chunk[256];
        for (;;)
        {
            const std::size_t n = capture_sink.read(chunk, sizeof chunk);
            if (n == 0U)
            {
                break;
            }
            if (std::fwrite(chunk, 1, n, fp) != n)
            {
                std::fclose(fp);
                return 1;
            }
        }
        if (std::fclose(fp) != 0)
        {
            return 1;
        }
    }

    const clio::trace::trace_stats tstats = clio::trace::stats();
    std::printf("traceparent: %s\ntracestate:  %s\n", tp_buf, ts_buf);
    std::printf("Summary: emitted=%u trace_emit_failed=%u child_matches_trace=%d\n",
                static_cast<unsigned>(logger.stats().emitted), tstats.emit_failed,
                (child.trace == root.trace && child.parent == root.span) ? 1 : 0);

    clio::trace::install(nullptr);
    clio::log::install(nullptr);
    return (tstats.emit_failed == 0U && child.trace == root.trace && child.parent == root.span) ? 0
                                                                                                : 1;
}
