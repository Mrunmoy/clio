// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 02: Structured events (`CLIO_EVENT`) and deferred binary formatting.
// Producers encode typed binary arguments into the ring without formatting text; a consumer
// inspects raw binary records first and formats them only at drain time via `text_sink`.

#include "clio/buffer/ring.hpp"
#include "clio/core/clock.hpp"
#include "clio/core/wire.hpp"
#include "clio/log.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/text_sink.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string_view>

namespace
{

alignas(8) std::uint8_t g_ring_mem[4096];
char g_line_buf[256];
std::atomic<std::uint64_t> g_ticks{0};

std::uint64_t read_clock(void*) noexcept
{
    return g_ticks.fetch_add(250, std::memory_order_relaxed);
}

const clio::clock_source k_clock{
    &read_clock,
    nullptr,
    clio::clock_domain{0, clio::clock_kind::monotonic, clio::sync_state::unsynchronised, 64,
                       1000000, 0},
};

struct binary_observer
{
    std::uint32_t log_records = 0;
    std::uint32_t event_records = 0;
    std::uint32_t total_raw_bytes = 0;
};

clio::status observe_binary(void* ctx, const clio::wire::parsed_record& rec,
                            clio::bytes_view raw) noexcept
{
    auto* obs = static_cast<binary_observer*>(ctx);
    obs->total_raw_bytes += static_cast<std::uint32_t>(raw.size);
    if (rec.h.k == clio::wire::kind::log)
    {
        ++obs->log_records;
    }
    else if (rec.h.k == clio::wire::kind::event)
    {
        ++obs->event_records;
    }
    return clio::status::ok;
}

clio::status stdout_writer(void*, const char* text, std::size_t len) noexcept
{
    return std::fwrite(text, 1, len, stdout) == len ? clio::status::ok : clio::status::io_error;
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

    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring)))
    {
        return 1;
    }

    binary_observer obs{};
    clio::sinks::callback_sink inspector(&observe_binary, &obs);

    clio::sinks::text_sink formatter;
    const clio::sinks::text_writer writer{&stdout_writer, nullptr};
    if (!clio::ok(formatter.init(writer, g_line_buf, sizeof g_line_buf)))
    {
        return 1;
    }

    if (!clio::ok(dispatch.attach(inspector)) || !clio::ok(dispatch.attach(formatter)))
    {
        return 1;
    }

    // Producer side: no printf/snprintf formatting occurs here; only tagged binary values are
    // written to the ring.
    const std::uint32_t channel = 2U;
    const std::int32_t offset_uv = -42;
    const float gain = 1.25f;
    const bool locked = true;
    const std::string_view bus_name = "spi1";
    const std::uint8_t frame_hdr[4] = {0xAA, 0x55, 0x01, 0x0F};
    const clio::bytes_arg raw_hdr{frame_hdr, sizeof frame_hdr};

    CLIO_INFO("Channel {} configured on {} (gain={}, locked={})", channel, bus_name, gain, locked);
    CLIO_EVENT(dma_transfer_done, channel, offset_uv, gain, locked, raw_hdr);
    CLIO_EVENT(bus_frame_rx, bus_name, raw_hdr);

    // Confirm nothing was formatted yet; all records sit as compact binary payloads in the ring.
    if (obs.log_records != 0U || obs.event_records != 0U)
    {
        std::fprintf(stderr, "expected deferred formatting on consumer drain\n");
        return 1;
    }

    while (dispatch.drain(16U) != 0U)
    {
    }
    if (!clio::ok(dispatch.flush()))
    {
        return 1;
    }

    std::printf("Summary: log_records=%u event_records=%u binary_bytes=%u\n", obs.log_records,
                obs.event_records, obs.total_raw_bytes);

    clio::log::install(nullptr);
    return (obs.log_records == 1U && obs.event_records == 2U && obs.total_raw_bytes > 0U) ? 0 : 1;
}
