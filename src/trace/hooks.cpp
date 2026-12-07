// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/trace/hooks.hpp"

#include "clio/core/config.hpp"
#include "clio/trace/tracer.hpp"

namespace clio::trace::hooks
{

#if CLIO_ENABLE && CLIO_ENABLE_TRACING

namespace
{

using ::clio::detail::type_list;
using detail::u32;

template <fixed_string Name, class Sig, fixed_string Fields>
using hook_desc =
    ::clio::detail::descriptor<wire::kind::trace, "clio", k_trace_level, Name, "", 0, Sig, Fields>;

using d_switch_in = hook_desc<"task_switch_in", type_list<u32, u32>, "op,task_id">;
using d_switch_out = hook_desc<"task_switch_out", type_list<u32, u32, u32>, "op,task_id,reason">;
using d_create =
    hook_desc<"task_create", type_list<u32, u32, const char*, u32>, "op,task_id,name,priority">;
using d_delete = hook_desc<"task_delete", type_list<u32, u32>, "op,task_id">;
using d_isr_enter = hook_desc<"interrupt_enter", type_list<u32, u32>, "op,irq">;
using d_isr_exit = hook_desc<"interrupt_exit", type_list<u32, u32>, "op,irq">;
using d_block = hook_desc<"block", type_list<u32, u32, u32>, "op,task_id,object_id">;
using d_wakeup = hook_desc<"wakeup", type_list<u32, u32, u32>, "op,task_id,object_id">;
using d_lock_acq = hook_desc<"lock_acquire", type_list<u32, u32>, "op,object_id">;
using d_lock_rel = hook_desc<"lock_release", type_list<u32, u32>, "op,object_id">;
using d_q_send = hook_desc<"queue_send", type_list<u32, u32, u32>, "op,object_id,depth">;
using d_q_recv = hook_desc<"queue_receive", type_list<u32, u32, u32>, "op,object_id,depth">;
using d_dma_sub =
    hook_desc<"dma_submit", type_list<u32, u32, u32, u32>, "op,channel,correlation_id,bytes">;
using d_dma_done =
    hook_desc<"dma_complete", type_list<u32, u32, u32, u32>, "op,channel,correlation_id,status">;
using d_timer = hook_desc<"timer_expire", type_list<u32, u32>, "op,timer_id">;
using d_state = hook_desc<"state_change", type_list<u32, u32, u32>, "op,machine_id,state">;
using d_deferred = hook_desc<"deferred_run", type_list<u32, u32>, "op,work_id">;

#define CLIO_DETAIL_HOOK_DICT(D)                                                                   \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_dict_##D = D::make()

CLIO_DETAIL_HOOK_DICT(d_switch_in);
CLIO_DETAIL_HOOK_DICT(d_switch_out);
CLIO_DETAIL_HOOK_DICT(d_create);
CLIO_DETAIL_HOOK_DICT(d_delete);
CLIO_DETAIL_HOOK_DICT(d_isr_enter);
CLIO_DETAIL_HOOK_DICT(d_isr_exit);
CLIO_DETAIL_HOOK_DICT(d_block);
CLIO_DETAIL_HOOK_DICT(d_wakeup);
CLIO_DETAIL_HOOK_DICT(d_lock_acq);
CLIO_DETAIL_HOOK_DICT(d_lock_rel);
CLIO_DETAIL_HOOK_DICT(d_q_send);
CLIO_DETAIL_HOOK_DICT(d_q_recv);
CLIO_DETAIL_HOOK_DICT(d_dma_sub);
CLIO_DETAIL_HOOK_DICT(d_dma_done);
CLIO_DETAIL_HOOK_DICT(d_timer);
CLIO_DETAIL_HOOK_DICT(d_state);
CLIO_DETAIL_HOOK_DICT(d_deferred);

#undef CLIO_DETAIL_HOOK_DICT

std::atomic<std::uint32_t> g_nesting[CLIO_TRACE_MAX_CORES];

template <class D, class... A>
inline void hook(op o, const A&... args) noexcept
{
    if (detail::active())
    {
        detail::emit_op(D::meta, o, static_cast<std::uint32_t>(args)...);
    }
}

} // namespace

void task_switch_in(std::uint32_t task_id) noexcept
{
    hook<d_switch_in>(op::task_switch_in, task_id);
}

void task_switch_out(std::uint32_t task_id, switch_reason reason) noexcept
{
    hook<d_switch_out>(op::task_switch_out, task_id, static_cast<std::uint32_t>(reason));
}

void task_create(std::uint32_t task_id, const char* name, std::uint32_t priority) noexcept
{
    if (detail::active())
    {
        detail::emit_op(d_create::meta, op::task_create, task_id, name, priority);
    }
}

void task_delete(std::uint32_t task_id) noexcept
{
    hook<d_delete>(op::task_delete, task_id);
}

void isr_enter(std::uint32_t irq) noexcept
{
    const std::uint8_t core = detail::core_id();
    if (core < CLIO_TRACE_MAX_CORES)
    {
        // Interrupts on one core nest LIFO, so load/store (no read-modify-write) is exact and
        // also works on cores without compare-and-swap.
        g_nesting[core].store(g_nesting[core].load(std::memory_order_relaxed) + 1U,
                              std::memory_order_relaxed);
    }
    else
    {
        saturating_increment(detail::g_isr_unbalanced);
    }
    hook<d_isr_enter>(op::interrupt_enter, irq);
}

void isr_exit(std::uint32_t irq) noexcept
{
    const std::uint8_t core = detail::core_id();
    const std::uint32_t depth =
        core < CLIO_TRACE_MAX_CORES ? g_nesting[core].load(std::memory_order_relaxed) : 0U;
    if (depth != 0)
    {
        g_nesting[core].store(depth - 1U, std::memory_order_relaxed);
    }
    else
    {
        saturating_increment(detail::g_isr_unbalanced);
    }
    hook<d_isr_exit>(op::interrupt_exit, irq);
}

std::uint32_t isr_nesting(std::uint8_t core) noexcept
{
    return core < CLIO_TRACE_MAX_CORES ? g_nesting[core].load(std::memory_order_relaxed) : 0U;
}

void block(std::uint32_t task_id, std::uint32_t object_id) noexcept
{
    hook<d_block>(op::block, task_id, object_id);
}

void wakeup(std::uint32_t task_id, std::uint32_t object_id) noexcept
{
    hook<d_wakeup>(op::wakeup, task_id, object_id);
}

void lock_acquire(std::uint32_t object_id) noexcept
{
    hook<d_lock_acq>(op::lock_acquire, object_id);
}

void lock_release(std::uint32_t object_id) noexcept
{
    hook<d_lock_rel>(op::lock_release, object_id);
}

void queue_send(std::uint32_t object_id, std::uint32_t depth) noexcept
{
    hook<d_q_send>(op::queue_send, object_id, depth);
}

void queue_receive(std::uint32_t object_id, std::uint32_t depth) noexcept
{
    hook<d_q_recv>(op::queue_receive, object_id, depth);
}

void dma_submit(std::uint32_t channel, std::uint32_t correlation_id, std::uint32_t bytes) noexcept
{
    hook<d_dma_sub>(op::dma_submit, channel, correlation_id, bytes);
}

void dma_complete(std::uint32_t channel, std::uint32_t correlation_id,
                  std::uint32_t status) noexcept
{
    hook<d_dma_done>(op::dma_complete, channel, correlation_id, status);
}

void timer_expire(std::uint32_t timer_id) noexcept
{
    hook<d_timer>(op::timer_expire, timer_id);
}

void state_change(std::uint32_t machine_id, std::uint32_t state) noexcept
{
    hook<d_state>(op::state_change, machine_id, state);
}

void deferred_run(std::uint32_t work_id) noexcept
{
    hook<d_deferred>(op::deferred_run, work_id);
}

std::uint32_t event_id(std::uint8_t op_code) noexcept
{
    switch (static_cast<op>(op_code))
    {
        case op::task_switch_in: return d_switch_in::meta.event_id;
        case op::task_switch_out: return d_switch_out::meta.event_id;
        case op::task_create: return d_create::meta.event_id;
        case op::task_delete: return d_delete::meta.event_id;
        case op::interrupt_enter: return d_isr_enter::meta.event_id;
        case op::interrupt_exit: return d_isr_exit::meta.event_id;
        case op::block: return d_block::meta.event_id;
        case op::wakeup: return d_wakeup::meta.event_id;
        case op::lock_acquire: return d_lock_acq::meta.event_id;
        case op::lock_release: return d_lock_rel::meta.event_id;
        case op::queue_send: return d_q_send::meta.event_id;
        case op::queue_receive: return d_q_recv::meta.event_id;
        case op::dma_submit: return d_dma_sub::meta.event_id;
        case op::dma_complete: return d_dma_done::meta.event_id;
        case op::timer_expire: return d_timer::meta.event_id;
        case op::state_change: return d_state::meta.event_id;
        case op::deferred_run: return d_deferred::meta.event_id;
        default: return 0;
    }
}

void reset_nesting() noexcept
{
    for (auto& n : g_nesting)
    {
        n.store(0, std::memory_order_relaxed);
    }
}

#else

void task_switch_in(std::uint32_t) noexcept {}
void task_switch_out(std::uint32_t, switch_reason) noexcept {}
void task_create(std::uint32_t, const char*, std::uint32_t) noexcept {}
void task_delete(std::uint32_t) noexcept {}
void isr_enter(std::uint32_t) noexcept {}
void isr_exit(std::uint32_t) noexcept {}
std::uint32_t isr_nesting(std::uint8_t) noexcept
{
    return 0;
}
void block(std::uint32_t, std::uint32_t) noexcept {}
void wakeup(std::uint32_t, std::uint32_t) noexcept {}
void lock_acquire(std::uint32_t) noexcept {}
void lock_release(std::uint32_t) noexcept {}
void queue_send(std::uint32_t, std::uint32_t) noexcept {}
void queue_receive(std::uint32_t, std::uint32_t) noexcept {}
void dma_submit(std::uint32_t, std::uint32_t, std::uint32_t) noexcept {}
void dma_complete(std::uint32_t, std::uint32_t, std::uint32_t) noexcept {}
void timer_expire(std::uint32_t) noexcept {}
void state_change(std::uint32_t, std::uint32_t) noexcept {}
void deferred_run(std::uint32_t) noexcept {}
std::uint32_t event_id(std::uint8_t) noexcept
{
    return 0;
}
void reset_nesting() noexcept {}

#endif

} // namespace clio::trace::hooks

namespace clio::trace::detail
{
void reset_hooks() noexcept
{
    hooks::reset_nesting();
}
} // namespace clio::trace::detail
