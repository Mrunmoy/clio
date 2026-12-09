// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Reference Zephyr RTOS integration for Clio using `clio/adapters/rtos/zephyr.hpp`.
// For the runnable real-kernel Zephyr suite (native_sim), see `tests/rtos/runtime/zephyr/`.

#include "clio/adapters/rtos/zephyr.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/trace.hpp"

#include <cstdint>
#include <zephyr/kernel.h>

namespace
{

alignas(8) std::uint8_t g_ring_mem[4096];
clio::buffer::mpsc_ring g_ring;
clio::log::logger g_logger;
clio::sinks::dispatcher g_dispatch;

const clio::context_source k_zephyr_ctx = clio::adapters::zephyr::make_context_source();
const clio::critical_section k_zephyr_cs = clio::adapters::zephyr::make_critical_section();
const clio::clock_source k_zephyr_clock = clio::adapters::zephyr::make_clock_source();

} // namespace

// With CONFIG_TRACING_USER=y, forward sys_trace_thread_switched_in/out to
// clio::adapters::zephyr::on_thread_switched_in() and on_thread_switched_out().
int clio_zephyr_example_run()
{
    clio::buffer::ring_config rcfg{};
    rcfg.priority_reserve = 512U;
    rcfg.cs = &k_zephyr_cs;
    if (!clio::ok(g_ring.init(g_ring_mem, sizeof g_ring_mem, rcfg)))
    {
        return -1;
    }
    if (!clio::ok(g_logger.init(g_ring, &k_zephyr_clock, &k_zephyr_ctx)))
    {
        return -1;
    }
    clio::log::install(&g_logger);

    clio::trace::install(&g_logger);
    clio::trace::set_context_source(&k_zephyr_ctx);
    clio::trace::set_id_lock(&k_zephyr_cs);
    clio::trace::set_enabled(true);

    if (!clio::ok(g_dispatch.init(g_ring)))
    {
        return -1;
    }

    for (std::uint32_t i = 0; i < 10U; ++i)
    {
        CLIO_TRACE_SCOPE("zephyr_loop");
        CLIO_INFO("Zephyr thread tick {}", i);
        while (g_dispatch.drain(16U) != 0U)
        {
        }
        k_msleep(10);
    }
    return 0;
}
