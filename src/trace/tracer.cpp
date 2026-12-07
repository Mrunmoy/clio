// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/trace/tracer.hpp"

namespace clio::trace
{

namespace detail
{
std::atomic<bool> g_enabled{true};
std::atomic<std::uint32_t> g_no_logger{0};
std::atomic<std::uint32_t> g_emit_failed{0};
std::atomic<std::uint32_t> g_isr_unbalanced{0};
} // namespace detail

namespace
{

// ARMv6-M has no exclusive monitor: read-modify-write atomics would need library helpers that
// bare-metal toolchains do not provide, so the installed critical section is used instead.
#if defined(__ARM_ARCH_6M__)
constexpr bool k_has_cas = false;
#else
constexpr bool k_has_cas = true;
#endif

std::atomic<log::logger*> g_logger{nullptr};
std::atomic<const context_source*> g_context{nullptr};
std::atomic<const critical_section*> g_lock{nullptr};
std::atomic<std::uint32_t> g_next_span{1};
std::atomic<std::uint32_t> g_next_correlation{1};
std::atomic<std::uint32_t> g_context_overflow{0};
std::atomic<std::uint32_t> g_depth_overflow{0};
std::atomic<std::uint32_t> g_unmatched{0};

struct frame
{
    std::uint32_t id;
    std::uint32_t name_key;
};

enum slot_state : std::uint8_t
{
    k_free = 0,
    k_claiming = 1,
    k_owned = 2,
};

// A slot is written only by its owning context (LIFO with respect to preempting contexts), so
// depth, overflow and stack need no atomics. state/key/isr are atomics because other contexts
// read them while searching for their own slot.
struct slot
{
    std::atomic<std::uint8_t> state{k_free};
    std::atomic<std::uint8_t> isr{0};
    std::atomic<std::uint32_t> key{0};
    std::uint8_t depth = 0;
    std::uint16_t overflow = 0;
    frame stack[CLIO_TRACE_MAX_DEPTH]{};
};

slot g_slots[CLIO_MAX_TRACE_CONTEXTS];

struct context_key
{
    std::uint32_t key;
    std::uint8_t isr;
};

context_key current_key() noexcept
{
    const context_source* c = g_context.load(std::memory_order_acquire);
    if (c == nullptr)
    {
        return {0, 0};
    }
    if (c->in_interrupt != nullptr && c->in_interrupt(c->ctx))
    {
        const std::uint32_t core = c->core_id != nullptr ? c->core_id(c->ctx) : 0U;
        const std::uint32_t irq = c->interrupt_id != nullptr ? c->interrupt_id(c->ctx) : 0U;
        return {(core << 16U) | irq, 1};
    }
    return {c->context_id != nullptr ? c->context_id(c->ctx) : 0U, 0};
}

slot* find_slot(context_key k) noexcept
{
    for (slot& s : g_slots)
    {
        if (s.state.load(std::memory_order_acquire) == k_owned &&
            s.key.load(std::memory_order_relaxed) == k.key &&
            s.isr.load(std::memory_order_relaxed) == k.isr)
        {
            return &s;
        }
    }
    return nullptr;
}

bool try_claim(std::atomic<std::uint8_t>& state) noexcept
{
    if constexpr (k_has_cas)
    {
        std::uint8_t expected = k_free;
        return state.compare_exchange_strong(expected, k_claiming, std::memory_order_acquire,
                                             std::memory_order_relaxed);
    }
    else
    {
        const critical_section* cs = g_lock.load(std::memory_order_acquire);
        const std::uint32_t saved = cs != nullptr ? cs->enter(cs->ctx) : 0U;
        const bool won = state.load(std::memory_order_relaxed) == k_free;
        if (won)
        {
            state.store(k_claiming, std::memory_order_relaxed);
        }
        if (cs != nullptr)
        {
            cs->exit(cs->ctx, saved);
        }
        return won;
    }
}

slot* claim_slot(context_key k) noexcept
{
    for (slot& s : g_slots)
    {
        if (s.state.load(std::memory_order_relaxed) == k_free && try_claim(s.state))
        {
            s.key.store(k.key, std::memory_order_relaxed);
            s.isr.store(k.isr, std::memory_order_relaxed);
            s.depth = 0;
            s.overflow = 0;
            s.state.store(k_owned, std::memory_order_release);
            return &s;
        }
    }
    return nullptr;
}

void release_if_idle(slot& s) noexcept
{
    if (s.depth == 0 && s.overflow == 0)
    {
        s.state.store(k_free, std::memory_order_release);
    }
}

std::uint32_t next_nonzero(std::atomic<std::uint32_t>& counter) noexcept
{
    if constexpr (k_has_cas)
    {
        std::uint32_t v = counter.fetch_add(1, std::memory_order_relaxed);
        if (v == 0)
        {
            v = counter.fetch_add(1, std::memory_order_relaxed);
        }
        return v;
    }
    else
    {
        const critical_section* cs = g_lock.load(std::memory_order_acquire);
        const std::uint32_t saved = cs != nullptr ? cs->enter(cs->ctx) : 0U;
        std::uint32_t v = counter.load(std::memory_order_relaxed);
        if (v == 0)
        {
            v = 1;
        }
        counter.store(v + 1U, std::memory_order_relaxed);
        if (cs != nullptr)
        {
            cs->exit(cs->ctx, saved);
        }
        return v;
    }
}

} // namespace

void install(log::logger* l) noexcept
{
    g_logger.store(l, std::memory_order_release);
}

log::logger* installed() noexcept
{
    return g_logger.load(std::memory_order_acquire);
}

void set_enabled(bool on) noexcept
{
    detail::g_enabled.store(on, std::memory_order_relaxed);
}

void set_context_source(const context_source* src) noexcept
{
    g_context.store(src, std::memory_order_release);
}

void set_id_lock(const critical_section* cs) noexcept
{
    g_lock.store(cs, std::memory_order_release);
}

trace_stats stats() noexcept
{
    trace_stats s;
    s.no_logger = detail::g_no_logger.load(std::memory_order_relaxed);
    s.emit_failed = detail::g_emit_failed.load(std::memory_order_relaxed);
    s.context_overflow = g_context_overflow.load(std::memory_order_relaxed);
    s.depth_overflow = g_depth_overflow.load(std::memory_order_relaxed);
    s.unmatched_end = g_unmatched.load(std::memory_order_relaxed);
    s.isr_unbalanced = detail::g_isr_unbalanced.load(std::memory_order_relaxed);
    return s;
}

void reset() noexcept
{
    for (slot& s : g_slots)
    {
        s.depth = 0;
        s.overflow = 0;
        s.key.store(0, std::memory_order_relaxed);
        s.isr.store(0, std::memory_order_relaxed);
        s.state.store(k_free, std::memory_order_release);
    }
    detail::g_no_logger.store(0, std::memory_order_relaxed);
    detail::g_emit_failed.store(0, std::memory_order_relaxed);
    detail::g_isr_unbalanced.store(0, std::memory_order_relaxed);
    g_context_overflow.store(0, std::memory_order_relaxed);
    g_depth_overflow.store(0, std::memory_order_relaxed);
    g_unmatched.store(0, std::memory_order_relaxed);
    g_next_span.store(1, std::memory_order_relaxed);
    g_next_correlation.store(1, std::memory_order_relaxed);
    g_logger.store(nullptr, std::memory_order_relaxed);
    g_context.store(nullptr, std::memory_order_relaxed);
    g_lock.store(nullptr, std::memory_order_relaxed);
    detail::reset_hooks();
    detail::g_enabled.store(true, std::memory_order_release);
}

std::uint32_t next_span_id() noexcept
{
    return next_nonzero(g_next_span);
}

std::uint32_t next_correlation_id() noexcept
{
    return next_nonzero(g_next_correlation);
}

std::uint32_t current_span() noexcept
{
    const slot* s = find_slot(current_key());
    if (s == nullptr || s->depth == 0)
    {
        return 0;
    }
    return s->stack[s->depth - 1U].id;
}

std::uint32_t open_depth() noexcept
{
    const slot* s = find_slot(current_key());
    return s == nullptr ? 0U : static_cast<std::uint32_t>(s->depth) + s->overflow;
}

namespace detail
{

log::logger* sink() noexcept
{
    log::logger* l = g_logger.load(std::memory_order_acquire);
    return l != nullptr ? l : log::installed();
}

std::uint8_t core_id() noexcept
{
    const context_source* c = g_context.load(std::memory_order_acquire);
    return (c != nullptr && c->core_id != nullptr) ? c->core_id(c->ctx) : std::uint8_t{0};
}

begun begin_span(const ::clio::detail::site& s, std::uint32_t name_key) noexcept
{
    const context_key k = current_key();
    slot* sl = find_slot(k);
    if (sl == nullptr)
    {
        sl = claim_slot(k);
    }
    if (sl == nullptr)
    {
        saturating_increment(g_context_overflow);
        return {0, begin_result::not_started};
    }
    if (sl->overflow != 0 || sl->depth >= CLIO_TRACE_MAX_DEPTH)
    {
        if (sl->overflow != 0xFFFFU)
        {
            ++sl->overflow;
        }
        saturating_increment(g_depth_overflow);
        return {0, begin_result::depth_overflow};
    }
    const std::uint32_t parent = sl->depth != 0 ? sl->stack[sl->depth - 1U].id : 0U;
    const std::uint32_t id = next_span_id();
    sl->stack[sl->depth] = {id, name_key};
    ++sl->depth;
    emit_op(s, op::span_begin, id, parent);
    return {id, begin_result::started};
}

void end_span(const ::clio::detail::site& s, std::uint32_t id) noexcept
{
    slot* sl = find_slot(current_key());
    if (sl != nullptr)
    {
        std::uint8_t i = sl->depth;
        while (i > 0 && sl->stack[i - 1U].id != id)
        {
            --i;
        }
        if (i > 0)
        {
            // Frames above the ended span were opened by CLIO_TRACE_BEGIN without END.
            for (std::uint8_t j = i; j < sl->depth; ++j)
            {
                saturating_increment(g_unmatched);
            }
            if (sl->overflow != 0)
            {
                saturating_increment(g_unmatched, sl->overflow);
                sl->overflow = 0;
            }
            sl->depth = static_cast<std::uint8_t>(i - 1U);
        }
        else
        {
            saturating_increment(g_unmatched);
        }
        release_if_idle(*sl);
    }
    else
    {
        saturating_increment(g_unmatched);
    }
    emit_op(s, op::span_end, id);
}

void end_named(const ::clio::detail::site& s, std::uint32_t name_key) noexcept
{
    slot* sl = find_slot(current_key());
    if (sl == nullptr)
    {
        saturating_increment(g_unmatched);
        return;
    }
    if (sl->overflow != 0)
    {
        --sl->overflow;
        release_if_idle(*sl);
        return;
    }
    if (sl->depth == 0 || sl->stack[sl->depth - 1U].name_key != name_key)
    {
        saturating_increment(g_unmatched);
        return;
    }
    --sl->depth;
    const std::uint32_t id = sl->stack[sl->depth].id;
    release_if_idle(*sl);
    emit_op(s, op::span_end, id);
}

void end_overflowed() noexcept
{
    slot* sl = find_slot(current_key());
    if (sl == nullptr || sl->overflow == 0)
    {
        saturating_increment(g_unmatched);
        return;
    }
    --sl->overflow;
    release_if_idle(*sl);
}

} // namespace detail

} // namespace clio::trace
