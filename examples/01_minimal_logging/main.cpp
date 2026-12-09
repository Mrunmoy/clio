// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 01: Minimal logging with static ring, session record, text sink, and optional binary
// capture file export for host decoding with `clio dict` and `clio decode`.

#include "clio/buffer/ring.hpp"
#include "clio/core/clock.hpp"
#include "clio/log.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/text_sink.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>

namespace
{

alignas(8) std::uint8_t g_ring_mem[4096];
alignas(8) std::uint8_t g_capture_mem[4096];
char g_line_buf[256];

std::atomic<std::uint64_t> g_ticks{1000};

std::uint64_t read_clock(void*) noexcept
{
    return g_ticks.fetch_add(100, std::memory_order_relaxed);
}

const clio::clock_source k_clock{
    &read_clock,
    nullptr,
    clio::clock_domain{0, clio::clock_kind::monotonic, clio::sync_state::unsynchronised, 64,
                       1000000, 0},
};

clio::status stdout_writer(void*, const char* text, std::size_t len) noexcept
{
    const std::size_t written = std::fwrite(text, 1, len, stdout);
    return written == len ? clio::status::ok : clio::status::io_error;
}

std::uint32_t next_seq(void* ctx) noexcept
{
    return static_cast<clio::log::logger*>(ctx)->next_sequence();
}

} // namespace

int main(int argc, char** argv)
{
    clio::buffer::mpsc_ring ring;
    if (!clio::ok(ring.init(g_ring_mem, sizeof g_ring_mem)))
    {
        std::fprintf(stderr, "ring.init failed\n");
        return 1;
    }

    clio::log::logger logger;
    if (!clio::ok(logger.init(ring, &k_clock)))
    {
        std::fprintf(stderr, "logger.init failed\n");
        return 1;
    }
    clio::log::install(&logger);

    clio::sinks::dispatcher_config dcfg{};
    dcfg.clock = &k_clock;
    dcfg.next_sequence = &next_seq;
    dcfg.sequence_ctx = &logger;

    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring, dcfg)))
    {
        std::fprintf(stderr, "dispatcher.init failed\n");
        return 1;
    }

    clio::sinks::text_sink console_sink;
    const clio::sinks::text_writer writer{&stdout_writer, nullptr};
    if (!clio::ok(console_sink.init(writer, g_line_buf, sizeof g_line_buf)))
    {
        std::fprintf(stderr, "text_sink.init failed\n");
        return 1;
    }

    clio::sinks::memory_sink capture_sink;
    if (!clio::ok(capture_sink.init(g_capture_mem, sizeof g_capture_mem)))
    {
        std::fprintf(stderr, "memory_sink.init failed\n");
        return 1;
    }

    if (!clio::ok(dispatch.attach(console_sink)) || !clio::ok(dispatch.attach(capture_sink)))
    {
        std::fprintf(stderr, "dispatcher.attach failed\n");
        return 1;
    }

    const std::uint8_t build_id[8] = {0xC1, 0x10, 0x00, 0x01, 0x20, 0x26, 0x00, 0x01};
    if (!clio::ok(
            clio::log::emit_session(logger, {build_id, sizeof build_id}, 1U, &k_clock.domain, 1U)))
    {
        std::fprintf(stderr, "emit_session failed\n");
        return 1;
    }

    const std::uint32_t sensor_id = 3U;
    const std::int32_t temp_mc = 24850;
    CLIO_INFO("Clio minimal logging started");
    CLIO_INFO("Sensor {} reading {} mC", sensor_id, temp_mc);
    CLIO_WARNING("Calibration age {} s exceeds nominal window", 3600U);
    CLIO_ERROR("Watchdog channel {} missed deadline", 1U);

    while (dispatch.drain(32U) != 0U)
    {
    }
    if (!clio::ok(dispatch.flush()))
    {
        std::fprintf(stderr, "dispatcher.flush failed\n");
        return 1;
    }

    if (argc > 1)
    {
        std::FILE* fp = std::fopen(argv[1], "wb");
        if (fp == nullptr)
        {
            std::fprintf(stderr, "failed to open capture output %s\n", argv[1]);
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

    const clio::log::logger_stats ls = logger.stats();
    const clio::sinks::dispatcher_stats ds = dispatch.stats();
    std::printf("Summary: emitted=%u dropped=%u delivered=%u captured_bytes=%zu\n",
                static_cast<unsigned>(ls.emitted), static_cast<unsigned>(ls.dropped),
                static_cast<unsigned>(ds.delivered), capture_sink.bytes_available());

    clio::log::install(nullptr);
    return (ls.emitted >= 5U && ls.dropped == 0U && ds.delivered == ls.emitted) ? 0 : 1;
}
