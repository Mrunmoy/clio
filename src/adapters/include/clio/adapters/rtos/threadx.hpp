// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Zero-overhead Eclipse ThreadX (Azure RTOS) adapter for Clio.
//
// Wires ThreadX thread identity, interrupt control critical sections, tick clock, and
// execution profile hooks into Clio's injected interfaces (clio::context_source,
// clio::critical_section, clio::clock_source, clio::trace::hooks).
//
// Header-only, freestanding-compatible, no exceptions, no RTTI, no heap allocation.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/config.hpp"
#include "clio/core/sync.hpp"
#include "clio/trace/hooks.hpp"

#include <cstdint>
#include <tx_api.h>

namespace clio::adapters::threadx
{

[[nodiscard]] inline std::uint32_t thread_id_from_ptr(const TX_THREAD* thread) noexcept
{
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(thread));
}

namespace detail
{

inline std::uint32_t current_context_id(void* /*ctx*/) noexcept
{
    return thread_id_from_ptr(tx_thread_identify());
}

#if defined(CLIO_THREADX_IN_ISR)
inline bool is_in_interrupt(void* /*ctx*/) noexcept
{
    return CLIO_THREADX_IN_ISR() != 0;
}
#endif

inline std::uint32_t enter_critical(void* /*ctx*/) noexcept
{
    return static_cast<std::uint32_t>(tx_interrupt_control(TX_INT_DISABLE));
}

inline void exit_critical(void* /*ctx*/, std::uint32_t state) noexcept
{
    (void)tx_interrupt_control(static_cast<UINT>(state));
}

inline std::uint64_t read_time(void* /*ctx*/) noexcept
{
    return static_cast<std::uint64_t>(tx_time_get());
}

} // namespace detail

// Returns a clio::context_source wired to tx_thread_identify().
// ThreadX does not expose a portable ISR-state query across all ports; callers may supply
// `in_isr_fn` (or define CLIO_THREADX_IN_ISR()) to populate the interrupt flag.
[[nodiscard]] inline constexpr clio::context_source
make_context_source(bool (*in_isr_fn)(void*) noexcept = nullptr,
                    void* in_isr_ctx = nullptr) noexcept
{
    clio::context_source src{};
    src.context_id = &detail::current_context_id;
    if (in_isr_fn != nullptr)
    {
        src.in_interrupt = in_isr_fn;
        src.ctx = in_isr_ctx;
    }
#if defined(CLIO_THREADX_IN_ISR)
    else
    {
        src.in_interrupt = &detail::is_in_interrupt;
    }
#endif
    return src;
}

// Returns a clio::critical_section wired to tx_interrupt_control().
[[nodiscard]] inline constexpr clio::critical_section make_critical_section() noexcept
{
    clio::critical_section cs{};
    cs.enter = &detail::enter_critical;
    cs.exit = &detail::exit_critical;
    return cs;
}

// Returns a clio::clock_source reading tx_time_get() (ISR-safe).
[[nodiscard]] inline constexpr clio::clock_source
make_clock_source(std::uint64_t tick_hz = static_cast<std::uint64_t>(TX_TIMER_TICKS_PER_SECOND),
                  std::uint8_t domain_id = 0) noexcept
{
    clio::clock_source clk{};
    clk.read = &detail::read_time;
    clk.domain.id = domain_id;
    clk.domain.kind = clio::clock_kind::monotonic;
    clk.domain.sync = clio::sync_state::unsynchronised;
    clk.domain.counter_bits = static_cast<std::uint8_t>(sizeof(ULONG) * 8U);
    clk.domain.frequency_hz = tick_hz;
    clk.domain.uncertainty_ns = 0xFFFFFFFFU;
    return clk;
}

// Execution profile hook helpers (ThreadX TX_EXECUTION_* callbacks).
inline void on_thread_enter(const TX_THREAD* thread = nullptr) noexcept
{
#if CLIO_ENABLE_TRACING
    const TX_THREAD* cur = (thread != nullptr) ? thread : tx_thread_identify();
    clio::trace::hooks::task_switch_in(thread_id_from_ptr(cur));
#else
    (void)thread;
#endif
}

inline void
on_thread_exit(const TX_THREAD* thread = nullptr,
               clio::trace::switch_reason reason = clio::trace::switch_reason::preempted) noexcept
{
#if CLIO_ENABLE_TRACING
    const TX_THREAD* cur = (thread != nullptr) ? thread : tx_thread_identify();
    clio::trace::hooks::task_switch_out(thread_id_from_ptr(cur), reason);
#else
    (void)thread;
    (void)reason;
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

} // namespace clio::adapters::threadx

// Convenience macros for ThreadX execution profile hook wiring.
#if CLIO_ENABLE_TRACING
#define CLIO_THREADX_EXECUTION_THREAD_ENTER(thread)                                                \
    ::clio::adapters::threadx::on_thread_enter((thread))
#define CLIO_THREADX_EXECUTION_THREAD_EXIT(thread)                                                 \
    ::clio::adapters::threadx::on_thread_exit((thread))
#define CLIO_THREADX_EXECUTION_ISR_ENTER(irq) ::clio::adapters::threadx::on_isr_enter((irq))
#define CLIO_THREADX_EXECUTION_ISR_EXIT(irq) ::clio::adapters::threadx::on_isr_exit((irq))
#else
#define CLIO_THREADX_EXECUTION_THREAD_ENTER(thread) ((void)0)
#define CLIO_THREADX_EXECUTION_THREAD_EXIT(thread) ((void)0)
#define CLIO_THREADX_EXECUTION_ISR_ENTER(irq) ((void)0)
#define CLIO_THREADX_EXECUTION_ISR_EXIT(irq) ((void)0)
#endif
