// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Acceptance firmware. The application part (run_application) is identical in every build
// configuration; only the platform setup below depends on whether Clio is compiled in.
//
// Channels: UART0 carries the binary Clio capture (COBS frames), UART1 a human console used for
// test verdicts and measurements.

#include "board.hpp"
#include "clio/compat/posix_syslog.h"
#include "clio/log.hpp"

#include <cstdint>
#include <cstdio>
#include <iostream>

namespace
{
int g_evaluated = 0;
unsigned expensive(unsigned v)
{
    ++g_evaluated;
    return v;
}
} // namespace

// ---- application code: unchanged across all configurations ---------------------------------
void run_application_phase1()
{
    unsigned channel = 3;
    unsigned bytes = 4096;
    std::printf("Acquisition started\n");
    std::clog << "Storage mounted\n";
    CLIO_INFO("Network connected");
    CLIO_EVENT(dma_completed, channel, bytes);

    openlog("acq", LOG_PID, LOG_USER);
    syslog(LOG_WARNING, "Disk %d%% full", 91);
    setlogmask(LOG_UPTO(LOG_ERR));
    syslog(LOG_INFO, "masked by setlogmask");
    syslog(LOG_ERR, "Sensor %s timeout", "imu0");
    closelog();

    CLIO_DEBUG("Writing {} bytes", expensive(512));            // storage: DEBUG compiled in
    CLIO_TRACE("trace detail {}", expensive(1));               // storage: TRACE compiled out
    CLIO_LOG_M(network, WARNING, "Link flap {}", expensive(2)); // network: below ERROR, removed
    CLIO_LOG_M(network, ERROR, "Link down {}", expensive(3));   // network: ERROR compiled in
}

void run_application_runtime_filtered()
{
    CLIO_INFO("Filtered at runtime {}", expensive(10));
    CLIO_ERROR("Error passes runtime filter {}", expensive(11));
}

void run_application_offline()
{
    for (unsigned i = 0; i < 3; ++i)
    {
        CLIO_WARNING("Logged with no transport {}", i);
    }
}

void run_application_reconnected()
{
    CLIO_NOTICE("Transport reconnected");
}

// ---- platform setup -------------------------------------------------------------------------
#if CLIO_ENABLE
#include "clio/compat/stdio.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/stream_sink.hpp"

namespace
{
alignas(8) std::uint8_t g_ring_mem[4096];
alignas(4) std::uint8_t g_staging[1024];
clio::buffer::mpsc_ring g_ring;
clio::log::logger g_logger;
clio::log::filter g_filter;
clio::sinks::dispatcher g_dispatch;
clio::sinks::stream_sink g_uart_sink;
extern "C" const std::uint8_t __build_id_note[];

// GNU build-id note: namesz, descsz, type (3), "GNU\0", descriptor.
clio::bytes_view gnu_build_id()
{
    const std::uint8_t* n = __build_id_note;
    auto u32 = [](const std::uint8_t* p) {
        return static_cast<std::uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
    };
    if (u32(n) != 4 || u32(n + 8) != 3 || u32(n + 4) > 32)
    {
        return {};
    }
    return {n + 16, u32(n + 4)};
}

std::uint64_t read_clock(void*) noexcept
{
    return board_ticks();
}
const clio::clock_source k_clock{&read_clock, nullptr,
                                 clio::clock_domain{1, clio::clock_kind::monotonic,
                                                    clio::sync_state::unsynchronised, 64,
                                                    1000000, 1000}};

std::size_t uart_write(void*, const std::uint8_t* d, std::size_t n) noexcept
{
    uart0_write(d, n);
    return n;
}
bool uart_ready(void*) noexcept
{
    return true;
}
std::uint32_t next_seq(void*) noexcept
{
    return g_logger.next_sequence();
}
int console_raw(void*, int, const char* buf, int len) noexcept
{
    console_write(buf, static_cast<std::size_t>(len));
    return len;
}

void drain_all()
{
    while (g_dispatch.drain(64) != 0)
    {
    }
    (void)g_dispatch.flush();
}
} // namespace

int main()
{
    board_init();
    console_puts("ACCEPT begin enabled\n");
    if (g_ring.init(g_ring_mem, sizeof g_ring_mem, 512) != clio::status::ok ||
        g_logger.init(g_ring, &k_clock) != clio::status::ok)
    {
        return 1;
    }
    clio::log::install(&g_logger);
    clio::log::install_filter(&g_filter);
    clio::sinks::dispatcher_config dc;
    dc.next_sequence = &next_seq;
    (void)g_dispatch.init(g_ring, dc);
    clio::sinks::transport t{&uart_write, &uart_ready, nullptr};
    clio::sinks::stream_sink_config sc;
    sc.transport_notifies = false;
    (void)g_uart_sink.init(t, g_staging, sizeof g_staging, sc);
    (void)g_dispatch.attach(g_uart_sink);
    clio::compat::stdio_config stdio;
    stdio.raw_write = &console_raw; // used only while bypassed
    clio::compat::stdio_configure(stdio);

    uart0_write(reinterpret_cast<const std::uint8_t*>("CLIOCAP1"), 8);
    (void)clio::log::emit_session(g_logger, gnu_build_id(), 0xB007,
                                  &k_clock.domain, 1);

    const std::uint32_t mallocs_before_app = board_malloc_calls();
    run_application_phase1();
    std::fflush(stdout);
    drain_all();
    console_u32("ACCEPT evaluated_phase1=", static_cast<std::uint32_t>(g_evaluated));

    // Runtime filtering within compiled-in limits.
    g_filter.set_global(clio::level::warning);
    run_application_runtime_filtered();
    g_filter.set_global(clio::level::trace);
    drain_all();
    console_u32("ACCEPT evaluated_total=", static_cast<std::uint32_t>(g_evaluated));

    // No transport attached: records are drained and counted as undelivered, not transmitted.
    clio::status d = g_dispatch.detach(g_uart_sink);
    console_puts(d == clio::status::ok ? "ACCEPT detached\n" : "ACCEPT detach failed\n");
    run_application_offline();
    drain_all();
    console_u32("ACCEPT undelivered=", g_dispatch.stats().undelivered);
    (void)g_dispatch.attach(g_uart_sink);
    run_application_reconnected();
    drain_all();
    (void)g_dispatch.emit_loss_now();
    (void)g_dispatch.flush();

    const auto ls = g_logger.stats();
    console_u32("ACCEPT logger_emitted=", ls.emitted);
    console_u32("ACCEPT logger_dropped=", ls.dropped);
    console_u32("ACCEPT ring_high_water=", g_ring.stats().high_water);
    console_u32("ACCEPT delivered=", g_dispatch.stats().delivered);
    console_u32("ACCEPT stdio_records=", clio::compat::stdio_statistics().records);
    console_u32("ACCEPT malloc_calls_during_app=", board_malloc_calls() - mallocs_before_app);
    console_u32("ACCEPT stack_high_water=", board_stack_high_water());
    console_puts("ACCEPT end\n");
    return 0;
}
#else
int main()
{
    board_init();
    console_puts("ACCEPT begin disabled\n");
    const std::uint32_t mallocs_before_app = board_malloc_calls();
    run_application_phase1();
    run_application_runtime_filtered();
    run_application_offline();
    run_application_reconnected();
    std::fflush(stdout);
    console_u32("ACCEPT evaluated_total=", static_cast<std::uint32_t>(g_evaluated));
    console_u32("ACCEPT malloc_calls_during_app=", board_malloc_calls() - mallocs_before_app);
    console_u32("ACCEPT stack_high_water=", board_stack_high_water());
    console_puts("ACCEPT end\n");
    return 0;
}
#endif
