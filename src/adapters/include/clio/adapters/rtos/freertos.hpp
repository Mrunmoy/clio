// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Zero-overhead FreeRTOS adapter for Clio.
//
// Wires FreeRTOS task/ISR context, critical sections, tick clock, and scheduler trace hooks
// into Clio's injected interfaces (clio::context_source, clio::critical_section,
// clio::clock_source, clio::trace::hooks).
//
// Header-only, freestanding-compatible, no exceptions, no RTTI, no heap allocation.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/config.hpp"
#include "clio/core/sync.hpp"
#include "clio/trace/hooks.hpp"

#include <FreeRTOS.h>

#include <cstdint>
#include <task.h>

namespace clio::adapters::freertos
{

[[nodiscard]] inline std::uint32_t task_id_from_handle(TaskHandle_t handle) noexcept
{
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(handle));
}

namespace detail
{

inline std::uint32_t current_context_id(void* /*ctx*/) noexcept
{
    return task_id_from_handle(xTaskGetCurrentTaskHandle());
}

inline bool is_in_interrupt(void* /*ctx*/) noexcept
{
    return xPortIsInsideInterrupt() != pdFALSE;
}

#if defined(portGET_CORE_ID)
inline std::uint8_t current_core_id(void* /*ctx*/) noexcept
{
    return static_cast<std::uint8_t>(portGET_CORE_ID());
}
#endif

inline std::uint32_t enter_critical(void* /*ctx*/) noexcept
{
    if (xPortIsInsideInterrupt() != pdFALSE)
    {
        return static_cast<std::uint32_t>(taskENTER_CRITICAL_FROM_ISR());
    }
    taskENTER_CRITICAL();
    return 0U;
}

inline void exit_critical(void* /*ctx*/, std::uint32_t state) noexcept
{
    if (xPortIsInsideInterrupt() != pdFALSE)
    {
        taskEXIT_CRITICAL_FROM_ISR(static_cast<UBaseType_t>(state));
        return;
    }
    taskEXIT_CRITICAL();
}

inline std::uint64_t read_tick_count(void* /*ctx*/) noexcept
{
    if (xPortIsInsideInterrupt() != pdFALSE)
    {
        return static_cast<std::uint64_t>(xTaskGetTickCountFromISR());
    }
    return static_cast<std::uint64_t>(xTaskGetTickCount());
}

} // namespace detail

// Returns a clio::context_source wired to FreeRTOS task handle and ISR state.
[[nodiscard]] inline constexpr clio::context_source make_context_source() noexcept
{
    clio::context_source src{};
    src.context_id = &detail::current_context_id;
#if defined(portGET_CORE_ID)
    src.core_id = &detail::current_core_id;
#endif
    src.in_interrupt = &detail::is_in_interrupt;
    return src;
}

// Returns a clio::critical_section safe from both task and ISR context.
[[nodiscard]] inline constexpr clio::critical_section make_critical_section() noexcept
{
    clio::critical_section cs{};
    cs.enter = &detail::enter_critical;
    cs.exit = &detail::exit_critical;
    return cs;
}

// Returns a clio::clock_source reading the FreeRTOS tick counter (ISR-safe).
[[nodiscard]] inline constexpr clio::clock_source
make_clock_source(std::uint8_t domain_id = 0) noexcept
{
    clio::clock_source clk{};
    clk.read = &detail::read_tick_count;
    clk.domain.id = domain_id;
    clk.domain.kind = clio::clock_kind::monotonic;
    clk.domain.sync = clio::sync_state::unsynchronised;
    clk.domain.counter_bits = static_cast<std::uint8_t>(sizeof(TickType_t) * 8U);
    clk.domain.frequency_hz = static_cast<std::uint64_t>(configTICK_RATE_HZ);
    clk.domain.uncertainty_ns = 0xFFFFFFFFU;
    return clk;
}

// Scheduler and kernel trace hook helpers.
inline void on_task_switched_in() noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::task_switch_in(task_id_from_handle(xTaskGetCurrentTaskHandle()));
#endif
}

inline void on_task_switched_out(
    clio::trace::switch_reason reason = clio::trace::switch_reason::preempted) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::task_switch_out(task_id_from_handle(xTaskGetCurrentTaskHandle()), reason);
#else
    (void)reason;
#endif
}

inline void on_task_create(TaskHandle_t handle, const char* name, UBaseType_t priority) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::task_create(task_id_from_handle(handle), name,
                                    static_cast<std::uint32_t>(priority));
#else
    (void)handle;
    (void)name;
    (void)priority;
#endif
}

inline void on_task_delete(TaskHandle_t handle) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::task_delete(task_id_from_handle(handle));
#else
    (void)handle;
#endif
}

inline void on_queue_send(const void* queue, UBaseType_t depth) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::queue_send(
        static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(queue)),
        static_cast<std::uint32_t>(depth));
#else
    (void)queue;
    (void)depth;
#endif
}

inline void on_queue_receive(const void* queue, UBaseType_t depth) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::queue_receive(
        static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(queue)),
        static_cast<std::uint32_t>(depth));
#else
    (void)queue;
    (void)depth;
#endif
}

} // namespace clio::adapters::freertos

// Convenience macros for FreeRTOSConfig.h trace hook wiring.
#if CLIO_ENABLE_TRACING
#define CLIO_FREERTOS_TRACE_TASK_SWITCHED_IN() ::clio::adapters::freertos::on_task_switched_in()
#define CLIO_FREERTOS_TRACE_TASK_SWITCHED_OUT() ::clio::adapters::freertos::on_task_switched_out()
#define CLIO_FREERTOS_TRACE_TASK_CREATE(handle, name, priority)                                    \
    ::clio::adapters::freertos::on_task_create((handle), (name), (priority))
#define CLIO_FREERTOS_TRACE_TASK_DELETE(handle) ::clio::adapters::freertos::on_task_delete((handle))
#else
#define CLIO_FREERTOS_TRACE_TASK_SWITCHED_IN() ((void)0)
#define CLIO_FREERTOS_TRACE_TASK_SWITCHED_OUT() ((void)0)
#define CLIO_FREERTOS_TRACE_TASK_CREATE(handle, name, priority) ((void)0)
#define CLIO_FREERTOS_TRACE_TASK_DELETE(handle) ((void)0)
#endif
