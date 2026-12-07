// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Tracing runtime: span identities, per-context open-span tracking and record emission.
//
// Records are Trace records (docs/EVENT_FORMAT.md, kind 4) produced through
// clio::log::logger::emit into the logger's ring. The instrumentation macros live in
// <clio/trace.hpp>; scheduler and driver hooks in <clio/trace/hooks.hpp>.
//
// Context safety:
// - set_enabled(), enabled(), next_span_id(), next_correlation_id(), the scope class and the
//   detail:: emitters are safe from tasks and ISRs (lock-free; no blocking, no allocation).
// - install(), set_context_source(), set_id_lock() are configuration calls: make them before
//   instrumentation runs or while it is quiescent.
// - reset() is for re-initialisation and tests only; it must not race with instrumentation.
//
// Open-span tracking: every execution context with at least one open synchronous span occupies
// one of CLIO_MAX_TRACE_CONTEXTS slots holding a stack of at most CLIO_TRACE_MAX_DEPTH frames.
// Contexts are told apart by the installed context_source: tasks by context_id(), interrupts by
// (core_id, interrupt_id). Without a context source all callers share one slot, which is only
// correct for a single execution context. When no slot is free or the stack is full, the span is
// not started (no begin and no end record) and the event is counted in trace_stats.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/descriptor.hpp"
#include "clio/core/fixed_string.hpp"
#include "clio/core/hash.hpp"
#include "clio/core/sync.hpp"
#include "clio/core/types.hpp"
#include "clio/core/wire.hpp"
#include "clio/log/logger.hpp"

#include <atomic>
#include <cstdint>

#ifndef CLIO_TRACE_MAX_DEPTH
#define CLIO_TRACE_MAX_DEPTH 8
#endif
#ifndef CLIO_TRACE_MAX_CORES
#define CLIO_TRACE_MAX_CORES 4
#endif

namespace clio::trace
{

static_assert(CLIO_MAX_TRACE_CONTEXTS >= 1, "CLIO_MAX_TRACE_CONTEXTS must be at least 1");
static_assert(CLIO_TRACE_MAX_DEPTH >= 1 && CLIO_TRACE_MAX_DEPTH <= 255,
              "CLIO_TRACE_MAX_DEPTH must be in 1..255");

// Trace record operations (docs/EVENT_FORMAT.md, "Trace record").
enum class op : std::uint8_t
{
    span_begin = 1,
    span_end = 2,
    instant = 3,
    counter = 4,
    async_begin = 5,
    async_end = 6,
    task_switch_in = 16,
    task_switch_out = 17,
    task_create = 18,
    task_delete = 19,
    interrupt_enter = 20,
    interrupt_exit = 21,
    block = 22,
    wakeup = 23,
    lock_acquire = 24,
    lock_release = 25,
    queue_send = 26,
    queue_receive = 27,
    dma_submit = 28,
    dma_complete = 29,
    timer_expire = 30,
    state_change = 31,
    deferred_run = 32,
    distributed_span = 40,
};

// Level stored in trace record headers and hashed into trace point identities.
inline constexpr std::uint8_t k_trace_level = CLIO_LEVEL_TRACE;

struct trace_stats
{
    std::uint32_t no_logger = 0;        // records discarded because no logger was installed
    std::uint32_t emit_failed = 0;      // logger rejected the record (ring full, too large)
    std::uint32_t context_overflow = 0; // span not started: no free context slot
    std::uint32_t depth_overflow = 0;   // span not started: context stack full
    std::uint32_t unmatched_end = 0;    // end with no matching open span
    std::uint32_t isr_unbalanced = 0;   // interrupt exit without enter, or core id out of range
};

// Logger receiving trace records. nullptr (default) means clio::log::installed().
void install(log::logger* l) noexcept;
[[nodiscard]] log::logger* installed() noexcept;

// Runtime switch, checked before any timestamp is read or any argument is evaluated.
void set_enabled(bool on) noexcept;

void set_context_source(const context_source* src) noexcept;

// Optional: on cores without compare-and-swap (ARMv6-M) span ids are allocated inside this
// critical section with plain loads and stores. Without it a lock-free fetch_add is used.
void set_id_lock(const critical_section* cs) noexcept;

[[nodiscard]] trace_stats stats() noexcept;
void reset() noexcept;

// Never returns 0 (0 means "no span" / "no parent"). Wraps modulo 2^32 skipping 0; ids are unique
// while fewer than 2^32 - 1 spans are allocated during the lifetime of an open span.
[[nodiscard]] std::uint32_t next_span_id() noexcept;
[[nodiscard]] std::uint32_t next_correlation_id() noexcept;

// Innermost open synchronous span of the calling context, 0 if none.
[[nodiscard]] std::uint32_t current_span() noexcept;
// Number of open synchronous spans of the calling context.
[[nodiscard]] std::uint32_t open_depth() noexcept;

namespace detail
{

extern std::atomic<bool> g_enabled;
extern std::atomic<std::uint32_t> g_no_logger;
extern std::atomic<std::uint32_t> g_emit_failed;
extern std::atomic<std::uint32_t> g_isr_unbalanced;

// Core of the calling context from the installed context source (0 without one).
[[nodiscard]] std::uint8_t core_id() noexcept;
void reset_hooks() noexcept;

[[nodiscard]] inline bool active() noexcept
{
    return g_enabled.load(std::memory_order_relaxed);
}

[[nodiscard]] log::logger* sink() noexcept;

template <class... A>
inline void emit(const ::clio::detail::site& s, const A&... args) noexcept
{
    log::logger* l = sink();
    if (l == nullptr)
    {
        saturating_increment(g_no_logger);
        return;
    }
    if (!::clio::ok(l->emit(s, args...)))
    {
        saturating_increment(g_emit_failed);
    }
}

template <class... A>
inline void emit_op(const ::clio::detail::site& s, op o, const A&... args) noexcept
{
    emit(s, static_cast<std::uint32_t>(o), args...);
}

enum class begin_result : std::uint8_t
{
    started,
    depth_overflow, // counted; the matching end must call end_overflowed()
    not_started,    // no context slot; counted; the matching end does nothing
};

struct begun
{
    std::uint32_t id;
    begin_result result;
};

// Synchronous spans. name_key identifies the trace point for manual END matching.
[[nodiscard]] begun begin_span(const ::clio::detail::site& s, std::uint32_t name_key) noexcept;
void end_span(const ::clio::detail::site& s, std::uint32_t id) noexcept;
void end_named(const ::clio::detail::site& s, std::uint32_t name_key) noexcept;
void end_overflowed() noexcept;

// Descriptor shapes for trace points. Every record carries `u op` first; the dictionary
// signature describes the record of the given operation.
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i64 = std::int64_t;

template <fixed_string Mod, fixed_string Name, fixed_string File, std::uint32_t Line>
using begin_desc = ::clio::detail::descriptor<wire::kind::trace, Mod, k_trace_level, Name, File,
                                              Line, ::clio::detail::type_list<u32, u32, u32>,
                                              "op,span_id,parent_span_id">;
template <fixed_string Mod, fixed_string Name, fixed_string File, std::uint32_t Line>
using end_desc = ::clio::detail::descriptor<wire::kind::trace, Mod, k_trace_level, Name, File, Line,
                                            ::clio::detail::type_list<u32, u32>, "op,span_id">;
template <fixed_string Mod, fixed_string Name, fixed_string File, std::uint32_t Line>
using counter_desc =
    ::clio::detail::descriptor<wire::kind::trace, Mod, k_trace_level, Name, File, Line,
                               ::clio::detail::type_list<u32, i64>, "op,value">;
template <fixed_string Mod, fixed_string Name, fixed_string File, std::uint32_t Line>
using async_desc =
    ::clio::detail::descriptor<wire::kind::trace, Mod, k_trace_level, Name, File, Line,
                               ::clio::detail::type_list<u32, u64>, "op,correlation_id">;

// Identity used to pair CLIO_TRACE_BEGIN with CLIO_TRACE_END: FNV-1a of module, 0, name.
template <fixed_string Mod, fixed_string Name>
inline constexpr std::uint32_t name_key_v =
    fnv1a(Name.data, Name.size(), fnv1a_byte(0, fnv1a(Mod.data, Mod.size())));

} // namespace detail

// RAII synchronous span. Constructed only by CLIO_TRACE_SCOPE (or directly with descriptor
// sites). When tracing is disabled at runtime the constructor does nothing else, and the
// destructor emits nothing.
class scope
{
public:
    scope(const ::clio::detail::site& begin_site, const ::clio::detail::site& end_site,
          std::uint32_t name_key) noexcept
        : m_end(&end_site)
    {
        if (detail::active())
        {
            const detail::begun b = detail::begin_span(begin_site, name_key);
            m_id = b.id;
            if (b.result == detail::begin_result::started)
            {
                m_state = state::started;
            }
            else if (b.result == detail::begin_result::depth_overflow)
            {
                m_state = state::overflowed;
            }
        }
    }
    ~scope()
    {
        if (m_state == state::started)
        {
            detail::end_span(*m_end, m_id);
        }
        else if (m_state == state::overflowed)
        {
            detail::end_overflowed();
        }
    }
    scope(const scope&) = delete;
    scope& operator=(const scope&) = delete;

    [[nodiscard]] std::uint32_t id() const noexcept
    {
        return m_id;
    }

private:
    enum class state : std::uint8_t
    {
        inactive,
        started,
        overflowed,
    };
    const ::clio::detail::site* m_end;
    std::uint32_t m_id = 0;
    state m_state = state::inactive;
};

} // namespace clio::trace
