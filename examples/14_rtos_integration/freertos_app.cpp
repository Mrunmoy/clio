// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Reference FreeRTOS integration for Clio using `clio/adapters/rtos/freertos.hpp`.
// For the runnable real-kernel FreeRTOS suite on QEMU Cortex-M3, see
// `tests/rtos/runtime/freertos/`.

#include "clio/adapters/rtos/freertos.hpp"
#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/stream_sink.hpp"
#include "clio/trace.hpp"

#include <FreeRTOS.h>

#include <cstdint>
#include <task.h>

namespace
{

alignas(8) std::uint8_t g_ring_mem[4096];
clio::buffer::mpsc_ring g_ring;
clio::log::logger g_logger;
clio::sinks::dispatcher g_dispatch;

const clio::context_source k_rtos_ctx = clio::adapters::freertos::make_context_source();
const clio::critical_section k_rtos_cs = clio::adapters::freertos::make_critical_section();
const clio::clock_source k_rtos_clock = clio::adapters::freertos::make_clock_source();

void sensor_task(void*)
{
    for (std::uint32_t seq = 0; seq < 10U; ++seq)
    {
        CLIO_TRACE_SCOPE("sensor_read");
        CLIO_INFO("FreeRTOS sensor tick {}", seq);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    vTaskDelete(nullptr);
}

void log_drain_task(void*)
{
    for (;;)
    {
        while (g_dispatch.drain(16U) != 0U)
        {
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

} // namespace

// Hook into FreeRTOSConfig.h:
//   #define traceTASK_SWITCHED_IN()  clio_freertos_trace_switch_in()
//   #define traceTASK_SWITCHED_OUT() clio_freertos_trace_switch_out()
extern "C" void clio_freertos_trace_switch_in(void)
{
    clio::adapters::freertos::on_task_switch_in(xTaskGetCurrentTaskHandle());
}

extern "C" void clio_freertos_trace_switch_out(void)
{
    clio::adapters::freertos::on_task_switch_out(xTaskGetCurrentTaskHandle());
}

int clio_freertos_example_init()
{
    clio::buffer::ring_config rcfg{};
    rcfg.priority_reserve = 512U;
    rcfg.cs = &k_rtos_cs;
    if (!clio::ok(g_ring.init(g_ring_mem, sizeof g_ring_mem, rcfg)))
    {
        return -1;
    }
    if (!clio::ok(g_logger.init(g_ring, &k_rtos_clock, &k_rtos_ctx)))
    {
        return -1;
    }
    clio::log::install(&g_logger);

    clio::trace::install(&g_logger);
    clio::trace::set_context_source(&k_rtos_ctx);
    clio::trace::set_id_lock(&k_rtos_cs);
    clio::trace::set_enabled(true);

    if (!clio::ok(g_dispatch.init(g_ring)))
    {
        return -1;
    }
    if (xTaskCreate(&sensor_task, "sensor", 512, nullptr, tskIDLE_PRIORITY + 2, nullptr) !=
            pdPASS ||
        xTaskCreate(&log_drain_task, "clio_drain", 512, nullptr, tskIDLE_PRIORITY + 1, nullptr) !=
            pdPASS)
    {
        return -1;
    }
    return 0;
}
