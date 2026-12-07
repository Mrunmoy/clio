// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Scheduler, interrupt and driver hooks.
//
// Clio does not own the scheduler. An RTOS port or driver calls these plain functions from its
// own hook points (for example FreeRTOS traceTASK_SWITCHED_IN, Zephyr sys_trace_*, or an ISR
// prologue). Each call emits one Trace record (docs/EVENT_FORMAT.md, ops 16..32) under a fixed
// trace point of module "clio" whose dictionary entry is part of this library.
//
// Every hook is safe from task and ISR context, never blocks and never allocates. Each returns
// immediately (before reading a timestamp) when tracing is disabled at runtime. When the library
// is built with tracing compiled out (CLIO_ENABLE_TRACING=0) the hooks are empty functions; a
// port that wants zero call overhead wraps its calls in `#if CLIO_ENABLE_TRACING`.
//
// The task, object, queue, timer, machine and work ids are port-defined opaque numbers (for
// example a TCB index or address); they are never interpreted by Clio.

#pragma once

#include <cstdint>

namespace clio::trace
{

enum class switch_reason : std::uint8_t
{
    preempted = 0,
    blocked = 1,
    yielded = 2,
    suspended = 3,
    deleted = 4,
    other = 5,
};

namespace hooks
{

void task_switch_in(std::uint32_t task_id) noexcept;
void task_switch_out(std::uint32_t task_id, switch_reason reason) noexcept;
// `name` is copied into the record (bounded by CLIO_MAX_STRING_ARG). nullptr is encoded "(null)".
void task_create(std::uint32_t task_id, const char* name, std::uint32_t priority) noexcept;
void task_delete(std::uint32_t task_id) noexcept;

// Interrupt entry / exit, nesting-aware. Call isr_enter first thing in the handler and isr_exit
// last. Nesting depth is tracked per core (core_id from the installed context source, 0
// without one; cores >= CLIO_TRACE_MAX_CORES are not tracked and counted as isr_unbalanced).
// An exit without enter is still recorded and counted.
void isr_enter(std::uint32_t irq) noexcept;
void isr_exit(std::uint32_t irq) noexcept;
// Current interrupt nesting depth of `core` (0 = thread mode).
[[nodiscard]] std::uint32_t isr_nesting(std::uint8_t core = 0) noexcept;

void block(std::uint32_t task_id, std::uint32_t object_id) noexcept;
void wakeup(std::uint32_t task_id, std::uint32_t object_id) noexcept;
void lock_acquire(std::uint32_t object_id) noexcept;
void lock_release(std::uint32_t object_id) noexcept;
void queue_send(std::uint32_t object_id, std::uint32_t depth) noexcept;
void queue_receive(std::uint32_t object_id, std::uint32_t depth) noexcept;
void dma_submit(std::uint32_t channel, std::uint32_t correlation_id, std::uint32_t bytes) noexcept;
void dma_complete(std::uint32_t channel, std::uint32_t correlation_id,
                  std::uint32_t status) noexcept;
void timer_expire(std::uint32_t timer_id) noexcept;
void state_change(std::uint32_t machine_id, std::uint32_t state) noexcept;
void deferred_run(std::uint32_t work_id) noexcept;

// Event ids of the hook trace points (dictionary kind 4, module "clio", level TRACE).
[[nodiscard]] std::uint32_t event_id(std::uint8_t op_code) noexcept;

} // namespace hooks
} // namespace clio::trace
