// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Zero-overhead Zephyr RTOS adapter for Clio.
//
// Wires Zephyr thread/ISR context, IRQ lock critical sections, uptime ticks clock, and
// sys_trace_* scheduler hooks into Clio's injected interfaces (clio::context_source,
// clio::critical_section, clio::clock_source, clio::trace::hooks).
//
// Header-only, freestanding-compatible, no exceptions, no RTTI, no heap allocation.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/config.hpp"
#include "clio/core/sync.hpp"
#include "clio/trace/hooks.hpp"

#include <cstdint>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>

namespace clio::adapters::zephyr
{

[[nodiscard]] inline std::uint32_t thread_id_from_tid(k_tid_t tid) noexcept
{
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(tid));
}

namespace detail
{

inline std::uint32_t current_context_id(void* /*ctx*/) noexcept
{
    return thread_id_from_tid(k_current_get());
}

inline bool is_in_interrupt(void* /*ctx*/) noexcept
{
    return k_is_in_isr();
}

#if defined(CONFIG_SMP) && defined(arch_curr_cpu)
inline std::uint8_t current_core_id(void* /*ctx*/) noexcept
{
    return static_cast<std::uint8_t>(arch_curr_cpu()->id);
}
#endif

inline std::uint32_t enter_critical(void* /*ctx*/) noexcept
{
    return static_cast<std::uint32_t>(irq_lock());
}

inline void exit_critical(void* /*ctx*/, std::uint32_t state) noexcept
{
    irq_unlock(static_cast<unsigned int>(state));
}

inline std::uint64_t read_uptime_ticks(void* /*ctx*/) noexcept
{
    return static_cast<std::uint64_t>(k_uptime_ticks());
}

} // namespace detail

// Returns a clio::context_source wired to Zephyr k_current_get() and k_is_in_isr().
[[nodiscard]] inline constexpr clio::context_source make_context_source() noexcept
{
    clio::context_source src{};
    src.context_id = &detail::current_context_id;
#if defined(CONFIG_SMP) && defined(arch_curr_cpu)
    src.core_id = &detail::current_core_id;
#endif
    src.in_interrupt = &detail::is_in_interrupt;
    return src;
}

// Returns a clio::critical_section wired to Zephyr irq_lock() / irq_unlock().
[[nodiscard]] inline constexpr clio::critical_section make_critical_section() noexcept
{
    clio::critical_section cs{};
    cs.enter = &detail::enter_critical;
    cs.exit = &detail::exit_critical;
    return cs;
}

// Returns a clio::clock_source reading Zephyr k_uptime_ticks() (ISR-safe, 64-bit monotonic).
[[nodiscard]] inline constexpr clio::clock_source
make_clock_source(std::uint8_t domain_id = 0) noexcept
{
    clio::clock_source clk{};
    clk.read = &detail::read_uptime_ticks;
    clk.domain.id = domain_id;
    clk.domain.kind = clio::clock_kind::monotonic;
    clk.domain.sync = clio::sync_state::unsynchronised;
    clk.domain.counter_bits = 64U;
    clk.domain.frequency_hz = static_cast<std::uint64_t>(CONFIG_SYS_CLOCK_TICKS_PER_SEC);
    clk.domain.uncertainty_ns = 0xFFFFFFFFU;
    return clk;
}

// Scheduler and ISR trace hook helpers for Zephyr sys_trace_* callbacks.
inline void on_thread_switched_in() noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::task_switch_in(thread_id_from_tid(k_current_get()));
#endif
}

inline void on_thread_switched_out(
    clio::trace::switch_reason reason = clio::trace::switch_reason::preempted) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::task_switch_out(thread_id_from_tid(k_current_get()), reason);
#else
    (void)reason;
#endif
}

inline void on_thread_create(k_tid_t tid, const char* name, int priority) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::task_create(thread_id_from_tid(tid), name,
                                    static_cast<std::uint32_t>(priority));
#else
    (void)tid;
    (void)name;
    (void)priority;
#endif
}

inline void on_thread_abort(k_tid_t tid) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::task_delete(thread_id_from_tid(tid));
#else
    (void)tid;
#endif
}

inline void on_isr_enter(std::uint32_t irq = 0) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::isr_enter(irq);
#else
    (void)irq;
#endif
}

inline void on_isr_exit(std::uint32_t irq = 0) noexcept
{
#if CLIO_ENABLE_TRACING
    clio::trace::hooks::isr_exit(irq);
#else
    (void)irq;
#endif
}

} // namespace clio::adapters::zephyr

// Convenience macros for Zephyr sys_trace_* hook wiring.
#if CLIO_ENABLE_TRACING
#define CLIO_ZEPHYR_SYS_TRACE_THREAD_SWITCHED_IN() ::clio::adapters::zephyr::on_thread_switched_in()
#define CLIO_ZEPHYR_SYS_TRACE_THREAD_SWITCHED_OUT()                                                \
    ::clio::adapters::zephyr::on_thread_switched_out()
#define CLIO_ZEPHYR_SYS_TRACE_ISR_ENTER(irq) ::clio::adapters::zephyr::on_isr_enter((irq))
#define CLIO_ZEPHYR_SYS_TRACE_ISR_EXIT(irq) ::clio::adapters::zephyr::on_isr_exit((irq))
#else
#define CLIO_ZEPHYR_SYS_TRACE_THREAD_SWITCHED_IN() ((void)0)
#define CLIO_ZEPHYR_SYS_TRACE_THREAD_SWITCHED_OUT() ((void)0)
#define CLIO_ZEPHYR_SYS_TRACE_ISR_ENTER(irq) ((void)0)
#define CLIO_ZEPHYR_SYS_TRACE_ISR_EXIT(irq) ((void)0)
#endif
