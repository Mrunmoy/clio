// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Reference Eclipse ThreadX integration for Clio using `clio/adapters/rtos/threadx.hpp`.
// For the runnable real-kernel ThreadX suite on Linux, see `tests/rtos/runtime/threadx/`.

#include "clio/adapters/rtos/threadx.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/trace.hpp"

#include <cstdint>
#include <tx_api.h>

namespace
{

alignas(8) std::uint8_t g_ring_mem[4096];
clio::buffer::mpsc_ring g_ring;
clio::log::logger g_logger;
clio::sinks::dispatcher g_dispatch;

const clio::context_source k_tx_ctx = clio::adapters::threadx::make_context_source();
const clio::critical_section k_tx_cs = clio::adapters::threadx::make_critical_section();
const clio::clock_source k_tx_clock = clio::adapters::threadx::make_clock_source();

TX_THREAD g_worker_thread;
alignas(8) std::uint8_t g_worker_stack[2048];

void worker_entry(ULONG)
{
    for (std::uint32_t i = 0; i < 10U; ++i)
    {
        CLIO_TRACE_SCOPE("tx_worker_step");
        CLIO_INFO("ThreadX worker iteration {}", i);
        (void)g_dispatch.drain(16U);
        tx_thread_sleep(1);
    }
}

} // namespace

// Register with ThreadX execution profile hooks if TX_ENABLE_EXECUTION_CHANGE_NOTIFY is enabled:
//   _tx_execution_thread_enter -> clio::adapters::threadx::on_thread_enter(tx_thread_identify())
//   _tx_execution_thread_exit  -> clio::adapters::threadx::on_thread_exit(tx_thread_identify())
int clio_threadx_example_init()
{
    clio::buffer::ring_config rcfg{};
    rcfg.priority_reserve = 512U;
    rcfg.cs = &k_tx_cs;
    if (!clio::ok(g_ring.init(g_ring_mem, sizeof g_ring_mem, rcfg)))
    {
        return -1;
    }
    if (!clio::ok(g_logger.init(g_ring, &k_tx_clock, &k_tx_ctx)))
    {
        return -1;
    }
    clio::log::install(&g_logger);

    clio::trace::install(&g_logger);
    clio::trace::set_context_source(&k_tx_ctx);
    clio::trace::set_id_lock(&k_tx_cs);
    clio::trace::set_enabled(true);

    if (!clio::ok(g_dispatch.init(g_ring)))
    {
        return -1;
    }
    const UINT st = tx_thread_create(&g_worker_thread, const_cast<CHAR*>("clio_worker"),
                                     &worker_entry, 0U, g_worker_stack, sizeof g_worker_stack, 10U,
                                     10U, TX_NO_TIME_SLICE, TX_AUTO_START);
    return st == TX_SUCCESS ? 0 : -1;
}
