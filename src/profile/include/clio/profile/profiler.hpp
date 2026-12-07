// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Scoped timing with inclusive / exclusive attribution, periodic-task deadline and jitter
// tracking, and CPU utilisation from idle accounting. No logging dependency: Profile record
// export is the separate clio::profile_export target.
//
// Time source: an injected clock_source (hardware cycle counter, OS tick, host clock). Ticks are
// subtracted modulo 2^counter_bits of the clock domain, so a 32-bit counter (DWT CYCCNT,
// PMCCNTR) works as long as every single measured interval is shorter than one wrap period
// (about 25 s at 168 MHz). Totals accumulate in 64 bits.
//
// Definitions (per profiler, i.e. per execution context):
// - inclusive time of an activation: elapsed time from enter to exit minus excluded time
//   (interrupts / preemption reported through exclude_begin / exclude_end) in between.
// - exclusive time: inclusive time minus the inclusive time of directly nested activations.
// - recursion: `inclusive` totals count each scope once per outermost activation (a recursive
//   re-entry is not added again); `exclusive` and `calls` count every activation;
//   `max_inclusive` is the longest single activation.
// - interrupted execution: an ISR (or the scheduler, when the task is switched out) calls
//   exclude_begin() / exclude_end() on the interrupted context's profiler. The excluded time is
//   subtracted from the inclusive and exclusive time of every open scope. Nesting is counted;
//   only the outermost exclusion measures time. ISR time can be profiled in a separate profiler
//   owned by the interrupt context.
//
// Context safety:
// - enter/exit/read/reset belong to the owning context (one profiler per task or per core's
//   interrupt context). read() from another context is only valid while the owner is not
//   running (suspended, or before it starts).
// - exclude_begin/exclude_end may be called from interrupts or the context-switch handler that
//   preempt the owner on the same core. The owner reads the excluded total lock-free with a
//   generation check, so a preemption never tears it.
// - Bounded: the scope table and the stack are caller-provided; overflow is counted, never
//   allocated. Lookups probe at most the table size.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/sync.hpp"
#include "clio/core/types.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace clio::profile
{

// Profile records use this level (docs/EVENT_FORMAT.md, kind 9); it is part of the identity.
inline constexpr std::uint8_t k_profile_level = CLIO_LEVEL_INFO;

// One aggregated scope. Caller-owned table element; id 0 marks an empty entry.
struct scope_entry
{
    std::uint32_t id = 0;
    std::uint16_t module_id = 0;
    const char* name = nullptr;
    std::uint64_t calls = 0;
    std::uint64_t inclusive = 0;
    std::uint64_t exclusive = 0;
    std::uint64_t max_inclusive = 0;
    std::uint32_t active = 0; // activations currently open (recursion depth)
};

// One open activation. Caller-owned stack element.
struct frame
{
    std::uint16_t entry = 0;
    std::uint64_t start = 0;
    std::uint64_t excluded_at_start = 0;
    std::uint64_t child = 0;
};

struct profiler_stats
{
    std::uint32_t stack_overflow = 0;       // enter() with a full stack: activation not measured
    std::uint32_t table_full = 0;           // enter() of an unknown scope with a full table
    std::uint32_t unmatched_exit = 0;       // exit() with nothing open
    std::uint32_t exclusion_unbalanced = 0; // exclude_end() without exclude_begin()
};

// 64-bit value written by one (preempting) context, read lock-free by the preempted one.
class split64
{
public:
    void store(std::uint64_t v) noexcept
    {
        m_gen.store(m_gen.load(std::memory_order_relaxed) + 1U, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        m_lo.store(static_cast<std::uint32_t>(v), std::memory_order_relaxed);
        m_hi.store(static_cast<std::uint32_t>(v >> 32U), std::memory_order_relaxed);
        m_gen.store(m_gen.load(std::memory_order_relaxed) + 1U, std::memory_order_release);
    }
    // Retries while the writer is active (odd generation) or the generation changed; bounded.
    // Returns true and stores a consistent snapshot in `out`, or false if retries were exhausted.
    [[nodiscard]] bool load(std::uint64_t& out, std::uint32_t* generation = nullptr) const noexcept
    {
        for (int i = 0; i < 8; ++i)
        {
            const std::uint32_t g1 = m_gen.load(std::memory_order_acquire);
            const std::uint32_t lo = m_lo.load(std::memory_order_relaxed);
            const std::uint32_t hi = m_hi.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            const std::uint32_t g2 = m_gen.load(std::memory_order_relaxed);
            if (g1 == g2 && (g1 & 1U) == 0)
            {
                out = (static_cast<std::uint64_t>(hi) << 32U) | lo;
                if (generation != nullptr)
                {
                    *generation = g1;
                }
                return true;
            }
        }
        return false;
    }
    [[nodiscard]] std::uint32_t generation() const noexcept
    {
        return m_gen.load(std::memory_order_acquire);
    }

private:
    std::atomic<std::uint32_t> m_gen{0};
    std::atomic<std::uint32_t> m_lo{0};
    std::atomic<std::uint32_t> m_hi{0};
};

class profiler
{
public:
    static constexpr std::uint16_t k_untracked = 0xFFFF;

    profiler() noexcept = default;
    profiler(const profiler&) = delete;
    profiler& operator=(const profiler&) = delete;

    // table_size and depth must be 1..65534. `clock` may be nullptr when only the *_at
    // functions are used; counter_bits then defaults to 64 (see set_counter_bits).
    status init(scope_entry* table, std::size_t table_size, frame* stack, std::size_t depth,
                const clock_source* clock = nullptr) noexcept;
    void set_counter_bits(std::uint8_t bits) noexcept;

    // Reads the clock. Every call that does not return unsupported (no clock) must be paired
    // with exit(). no_space when the stack or the scope table is full (counted): the activation
    // is not measured and its time stays in the enclosing activation's exclusive time.
    status enter(std::uint32_t id, const char* name = nullptr, std::uint16_t module = 0) noexcept;
    status exit() noexcept;
    // Explicit timestamps (ticks of the clock domain).
    status enter_at(std::uint32_t id, std::uint64_t now, const char* name = nullptr,
                    std::uint16_t module = 0) noexcept;
    status exit_at(std::uint64_t now) noexcept;

    // Interrupt / preemption accounting (see header comment).
    void exclude_begin() noexcept;
    void exclude_end() noexcept;
    void exclude_begin_at(std::uint64_t now) noexcept;
    void exclude_end_at(std::uint64_t now) noexcept;
    [[nodiscard]] std::uint64_t excluded_total() const noexcept
    {
        std::uint64_t v = 0;
        return m_excluded.load(v) ? v : 0U;
    }

    [[nodiscard]] std::size_t capacity() const noexcept
    {
        return m_table_size;
    }
    // Copies table entry `index` (0..capacity-1); not_found for an empty entry.
    status read(std::size_t index, scope_entry& out) const noexcept;
    status find(std::uint32_t id, scope_entry& out) const noexcept;
    [[nodiscard]] std::uint32_t depth() const noexcept
    {
        return m_depth + m_overflow;
    }
    [[nodiscard]] profiler_stats stats() const noexcept
    {
        profiler_stats s = m_stats;
        s.exclusion_unbalanced = m_exclusion_unbalanced.load(std::memory_order_relaxed);
        return s;
    }
    // Clears all aggregates (keeps scope identities). Owner context, nothing open.
    void reset_totals() noexcept;
    [[nodiscard]] const clock_source* clock() const noexcept
    {
        return m_clock;
    }

private:
    [[nodiscard]] std::uint64_t elapsed(std::uint64_t from, std::uint64_t to) const noexcept
    {
        return (to - from) & m_mask;
    }
    bool sample(std::uint64_t& now, std::uint64_t& excluded) const noexcept;
    std::uint16_t lookup(std::uint32_t id, const char* name, std::uint16_t module) noexcept;
    status push(std::uint32_t id, std::uint64_t now, std::uint64_t excluded, const char* name,
                std::uint16_t module) noexcept;
    status pop(std::uint64_t now, std::uint64_t excluded) noexcept;

    scope_entry* m_table = nullptr;
    std::size_t m_table_size = 0;
    frame* m_stack = nullptr;
    std::uint16_t m_stack_size = 0;
    std::uint16_t m_depth = 0;
    std::uint32_t m_overflow = 0;
    const clock_source* m_clock = nullptr;
    std::uint64_t m_mask = ~std::uint64_t{0};
    profiler_stats m_stats{};
    // Written by excluding contexts only.
    std::atomic<std::uint32_t> m_exclusion_depth{0};
    std::atomic<std::uint32_t> m_exclusion_unbalanced{0};
    std::uint64_t m_exclusion_start = 0;
    std::uint64_t m_excluded_writer = 0;
    split64 m_excluded;
};

// Periodic task supervision. release() when a job is released (or starts), complete() when it
// finishes. Times are ticks of one clock domain, compared modulo 2^counter_bits. One context
// at a time (normally the task itself).
struct periodic_stats
{
    std::uint64_t activations = 0;
    std::uint64_t completions = 0;
    std::uint64_t deadline_misses = 0; // response time > deadline (incl. abandoned jobs)
    std::uint64_t overruns = 0;        // release while the previous job had not completed
    std::uint64_t max_response = 0;
    std::uint64_t min_interval = 0; // between consecutive releases (0 until two releases)
    std::uint64_t max_interval = 0;
    std::uint64_t max_jitter = 0; // max |release interval - period|
    std::uint64_t jitter_sum = 0; // sum of |release interval - period| (mean = sum / n)
    std::uint64_t jitter_samples = 0;
};

class periodic_monitor
{
public:
    // period > 0; deadline relative to release (often == period).
    status init(std::uint64_t period, std::uint64_t deadline,
                std::uint8_t counter_bits = 64) noexcept;
    void release(std::uint64_t now) noexcept;
    // completion of the most recent release; ignored (not counted) if no job is open.
    void complete(std::uint64_t now) noexcept;
    [[nodiscard]] const periodic_stats& stats() const noexcept
    {
        return m_stats;
    }

private:
    std::uint64_t m_period = 0;
    std::uint64_t m_deadline = 0;
    std::uint64_t m_mask = ~std::uint64_t{0};
    std::uint64_t m_last_release = 0;
    bool m_have_release = false;
    bool m_open = false;
    periodic_stats m_stats{};
};

// CPU utilisation from idle-time accounting.
//
// Assumptions (the estimate is only as good as these):
// 1. idle_enter() is called when the idle task/loop starts running and idle_exit() when it stops
//    (normally from the scheduler's switch-in / switch-out hooks of the idle task, or around
//    WFI/WFE in a bare-metal loop). Time between them counts as idle.
// 2. Interrupts taken while idle are idle time unless reported with interrupt_enter() /
//    interrupt_exit(), which pause idle accounting (nesting-aware).
// 3. The clock keeps counting in sleep states used by the idle path (DWT CYCCNT, for example,
//    stops when the core clock is gated, which makes idle time disappear and inflates
//    utilisation: use a timer that runs in sleep).
// 4. On SMP each core needs its own estimator.
// Busy = window - idle. Calls from different contexts are serialised by the optional
// critical section given to init(); without it every call must come from contexts that do not
// preempt each other mid-call (e.g. all from scheduler hooks running with interrupts masked).
class utilisation
{
public:
    void init(std::uint64_t now, const critical_section* cs = nullptr,
              std::uint8_t counter_bits = 64) noexcept;
    void idle_enter(std::uint64_t now) noexcept;
    void idle_exit(std::uint64_t now) noexcept;
    void interrupt_enter(std::uint64_t now) noexcept;
    void interrupt_exit(std::uint64_t now) noexcept;
    // Busy share of [window start, now] in parts per million, then starts a new window.
    // invalid_argument for an empty window.
    status sample(std::uint64_t now, std::uint32_t& busy_ppm) noexcept;

private:
    struct guard;
    void account(std::uint64_t now) noexcept;
    [[nodiscard]] bool counting() const noexcept
    {
        return m_idle && m_irq_depth == 0;
    }

    const critical_section* m_cs = nullptr;
    std::uint64_t m_mask = ~std::uint64_t{0};
    std::uint64_t m_window_start = 0;
    std::uint64_t m_mark = 0; // last time idle accounting advanced
    std::uint64_t m_idle_ticks = 0;
    std::uint32_t m_irq_depth = 0;
    bool m_idle = false;
};

} // namespace clio::profile
