// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Metric registry over caller-owned storage.
//
// A registry holds up to N metric slots supplied by the caller. Applications register metrics
// from descriptors, update them through small handles, and read them with snapshot(). Nothing
// here depends on logging: exporting snapshots as Metric records is the separate
// clio::metrics_export target (<clio/metrics/export.hpp>).
//
// Concurrency (per type; all updates are lock-free, never block and never allocate, and are
// safe from tasks and ISRs on targets with compare-and-swap):
// - counter, up_down_counter: one atomic read-modify-write; exact under concurrency.
// - gauge: one atomic store; last writer wins.
// - high_water: compare-and-swap maximum; exact.
// - min_max: min, max and count are separate atomics: each is exact, but a snapshot taken
//   while an update runs can see the new count with the old min/max (or the reverse).
// - histogram: every bucket, the count and the sum are independent atomics. Each is exact, but
//   a snapshot is NOT atomic across them: during concurrent updates the bucket total can differ
//   from `count` by the number of in-flight record() calls.
// - snapshot() is lock-free and may run concurrently with updates (see above for consistency).
// - add() (registration) is lock-free. Duplicate detection and the cardinality cap are exact
//   only when registrations of the same family are not concurrent; register at start-up.
//
// Value width: values are stored in 64-bit atomics where they are lock-free
// (CLIO_METRICS_ATOMIC64 = 1: hosts, AArch64, x86) and in 32-bit atomics otherwise (Cortex-M,
// Cortex-A32), which narrows the saturation limits accordingly (see k_counter_max etc.). ARMv6-M
// (Cortex-M0/M0+) has no compare-and-swap and is not supported by this registry.
//
// Overflow policy, per metric (descriptor.policy):
// - saturate (default): a value that would leave its range sticks at the limit and sets the
//   saturated flag (Metric record flags bit0). Saturation is sticky until reset_value().
// - wrap: counters wrap modulo the storage width and set the saturated flag on each wrap; other
//   types always saturate.

#pragma once

#include "clio/core/config.hpp"
#include "clio/core/hash.hpp"
#include "clio/core/sync.hpp"
#include "clio/core/types.hpp"
#include "clio/core/wire.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

#ifndef CLIO_METRICS_ATOMIC64
#if defined(__GCC_ATOMIC_LLONG_LOCK_FREE) && __GCC_ATOMIC_LLONG_LOCK_FREE == 2
#define CLIO_METRICS_ATOMIC64 1
#else
#define CLIO_METRICS_ATOMIC64 0
#endif
#endif
// Histogram buckets including the overflow bucket.
#ifndef CLIO_METRICS_MAX_BUCKETS
#define CLIO_METRICS_MAX_BUCKETS 16
#endif
#ifndef CLIO_METRICS_MAX_LABELS
#define CLIO_METRICS_MAX_LABELS 4
#endif

namespace clio::metrics
{

static_assert(CLIO_METRICS_MAX_BUCKETS >= 2 && CLIO_METRICS_MAX_BUCKETS <= 255,
              "CLIO_METRICS_MAX_BUCKETS must be in 2..255");

// Metric record types (docs/EVENT_FORMAT.md, "Metric record").
enum class metric_type : std::uint8_t
{
    counter = 1,
    up_down = 2,
    gauge = 3,
    histogram = 4,
    min_max = 5,
    high_water = 6,
};

enum class overflow_policy : std::uint8_t
{
    saturate = 0,
    wrap = 1,
};

// Level of Metric record headers, also hashed into metric identities.
inline constexpr std::uint8_t k_metric_level = CLIO_LEVEL_INFO;
inline constexpr std::uint8_t f_saturated = 1U << 0U;

using word = std::conditional_t<CLIO_METRICS_ATOMIC64 != 0, std::uint64_t, std::uint32_t>;
using sword = std::make_signed_t<word>;

// Ranges. Counters are encoded as `i value`, so they stop at the signed maximum.
inline constexpr std::uint64_t k_counter_max =
    static_cast<std::uint64_t>(std::numeric_limits<sword>::max());
inline constexpr std::int64_t k_value_max = std::numeric_limits<sword>::max();
inline constexpr std::int64_t k_value_min = std::numeric_limits<sword>::min();
inline constexpr std::uint64_t k_count_max = std::numeric_limits<word>::max();

struct label
{
    const char* key;
    const char* value;
};

// Everything referenced by pointer (strings, bounds, labels) must outlive the registry.
struct metric_descriptor
{
    const char* name = nullptr; // nullptr: compiled-out descriptor; add() returns disabled
    const char* unit = "";
    const char* module = "default";
    metric_type type = metric_type::counter;
    overflow_policy policy = overflow_policy::saturate;
    std::uint32_t id = 0;        // 0: computed by add() from module, name, labels, type, buckets
    std::uint16_t module_id = 0; // 0: computed from module
    // Histogram: strictly increasing finite upper bounds (inclusive); an overflow bucket
    // (bound INT64_MAX) is added after them. At most CLIO_METRICS_MAX_BUCKETS - 1 bounds.
    const std::int64_t* bounds = nullptr;
    std::uint8_t bound_count = 0;
    const label* labels = nullptr;
    std::uint8_t label_count = 0;
    // Maximum number of label sets (series) registered under this module and name.
    std::uint16_t max_series = 1;
};

// Signature characters of a Metric record's arguments for a type (docs/EVENT_FORMAT.md).
// Returns the number of characters written (without NUL), 0 if `cap` is too small.
std::size_t metric_signature(metric_type t, std::uint8_t bucket_count, char* out,
                             std::size_t cap) noexcept;

// Identity: FNV-1a-32 over kind 5, level k_metric_level, module, 0, text, 0, signature, where
// text is the name, or for labelled series `name{k1=v1,k2=v2}` with labels in descriptor order.
[[nodiscard]] std::uint32_t metric_identity(const metric_descriptor& d) noexcept;

namespace detail
{
enum slot_state : std::uint8_t
{
    k_free = 0,
    k_claiming = 1,
    k_ready = 2,
};
inline constexpr std::uint8_t f_has_value = 1U << 7U;
} // namespace detail

// One registered metric. Caller-owned; contents are managed by the registry.
struct metric_slot
{
    std::atomic<std::uint8_t> state{detail::k_free};
    std::atomic<std::uint8_t> flags{0};
    metric_type type = metric_type::counter;
    overflow_policy policy = overflow_policy::saturate;
    std::uint8_t bucket_count = 0;
    std::uint16_t module_id = 0;
    std::uint16_t max_series = 1;
    std::uint32_t id = 0;
    std::uint32_t family = 0;
    const char* name = nullptr;
    const char* unit = nullptr;
    const std::int64_t* bounds = nullptr;
    std::atomic<word>* buckets = nullptr;
    std::atomic<sword> a{0}; // value / min / sum
    std::atomic<sword> b{0}; // max
    std::atomic<word> count{0};
};

// Histogram bucket storage for B finite bounds (B + 1 buckets).
template <std::size_t B>
struct histogram_storage
{
    static_assert(B + 1 <= CLIO_METRICS_MAX_BUCKETS, "too many histogram bounds");
    std::atomic<word> buckets[B + 1]{};
};

struct metric_snapshot
{
    std::uint32_t id = 0;
    std::uint16_t module_id = 0;
    metric_type type = metric_type::counter;
    std::uint8_t flags = 0;
    const char* name = nullptr;
    const char* unit = nullptr;
    std::int64_t value = 0;                          // counter, up_down, gauge, high_water
    std::int64_t min = 0;                            // min_max (0 when count == 0)
    std::int64_t max = 0;                            // min_max (0 when count == 0)
    std::uint64_t count = 0;                         // min_max, histogram
    std::int64_t sum = 0;                            // histogram
    std::uint8_t bucket_count = 0;                   // histogram, including overflow
    std::int64_t bounds[CLIO_METRICS_MAX_BUCKETS]{}; // last = INT64_MAX
    std::uint64_t buckets[CLIO_METRICS_MAX_BUCKETS]{};
};

namespace detail
{

inline void set_flag(metric_slot& s) noexcept
{
    if ((s.flags.load(std::memory_order_relaxed) & f_saturated) == 0)
    {
        s.flags.fetch_or(f_saturated, std::memory_order_relaxed);
    }
}

// Saturating unsigned add on `w`, limit `max`.
inline void sat_add(std::atomic<word>& w, std::uint64_t n, std::uint64_t max,
                    metric_slot& s) noexcept
{
    word cur = w.load(std::memory_order_relaxed);
    for (;;)
    {
        const std::uint64_t c = cur;
        const bool over = n > max - c;
        const auto next = static_cast<word>(over ? max : c + n);
        if (over)
        {
            set_flag(s);
        }
        if (next == cur || w.compare_exchange_weak(cur, next, std::memory_order_relaxed,
                                                   std::memory_order_relaxed))
        {
            return;
        }
    }
}

// Saturating signed add on `v`.
inline void sat_add_signed(std::atomic<sword>& v, std::int64_t d, metric_slot& s) noexcept
{
    sword cur = v.load(std::memory_order_relaxed);
    for (;;)
    {
        const std::int64_t c = cur;
        std::int64_t r = 0;
        bool over = __builtin_add_overflow(c, d, &r);
        if (over || r > k_value_max || r < k_value_min)
        {
            over = true;
            r = d > 0 ? k_value_max : k_value_min;
        }
        if (over)
        {
            set_flag(s);
        }
        const auto next = static_cast<sword>(r);
        if (next == cur || v.compare_exchange_weak(cur, next, std::memory_order_relaxed,
                                                   std::memory_order_relaxed))
        {
            return;
        }
    }
}

inline sword clamp(std::int64_t v, metric_slot& s) noexcept
{
    if (v > k_value_max)
    {
        set_flag(s);
        return static_cast<sword>(k_value_max);
    }
    if (v < k_value_min)
    {
        set_flag(s);
        return static_cast<sword>(k_value_min);
    }
    return static_cast<sword>(v);
}

inline void store_max(std::atomic<sword>& v, sword x) noexcept
{
    sword cur = v.load(std::memory_order_relaxed);
    while (x > cur &&
           !v.compare_exchange_weak(cur, x, std::memory_order_relaxed, std::memory_order_relaxed))
    {
    }
}

inline void store_min(std::atomic<sword>& v, sword x) noexcept
{
    sword cur = v.load(std::memory_order_relaxed);
    while (x < cur &&
           !v.compare_exchange_weak(cur, x, std::memory_order_relaxed, std::memory_order_relaxed))
    {
    }
}

} // namespace detail

// Handles. A default-constructed handle (or one from a disabled descriptor) ignores updates.
class handle_base
{
public:
    [[nodiscard]] bool valid() const noexcept
    {
        return m_slot != nullptr;
    }
    [[nodiscard]] metric_slot* slot() const noexcept
    {
        return m_slot;
    }
    void bind(metric_slot* s) noexcept
    {
        m_slot = s;
    }

protected:
    metric_slot* m_slot = nullptr;
};

class counter : public handle_base
{
public:
    static constexpr metric_type k_type = metric_type::counter;
    void add(std::uint64_t n) noexcept
    {
        if (m_slot == nullptr)
        {
            return;
        }
        // Counters live in `count` (unsigned) and are reported as `i value`.
        if (m_slot->policy == overflow_policy::wrap)
        {
            word cur = m_slot->count.load(std::memory_order_relaxed);
            for (;;)
            {
                const std::uint64_t next64 = (static_cast<std::uint64_t>(cur) + n) & k_counter_max;
                if (next64 < cur || n > k_counter_max)
                {
                    detail::set_flag(*m_slot);
                }
                if (m_slot->count.compare_exchange_weak(cur, static_cast<word>(next64),
                                                        std::memory_order_relaxed,
                                                        std::memory_order_relaxed))
                {
                    return;
                }
            }
        }
        detail::sat_add(m_slot->count, n, k_counter_max, *m_slot);
    }
    void inc() noexcept
    {
        add(1);
    }
};

class up_down_counter : public handle_base
{
public:
    static constexpr metric_type k_type = metric_type::up_down;
    void add(std::int64_t d) noexcept
    {
        if (m_slot != nullptr)
        {
            detail::sat_add_signed(m_slot->a, d, *m_slot);
        }
    }
    void inc() noexcept
    {
        add(1);
    }
    void dec() noexcept
    {
        add(-1);
    }
};

class gauge : public handle_base
{
public:
    static constexpr metric_type k_type = metric_type::gauge;
    void set(std::int64_t v) noexcept
    {
        if (m_slot != nullptr)
        {
            m_slot->a.store(detail::clamp(v, *m_slot), std::memory_order_relaxed);
        }
    }
};

class high_water : public handle_base
{
public:
    static constexpr metric_type k_type = metric_type::high_water;
    void record(std::int64_t v) noexcept
    {
        if (m_slot != nullptr)
        {
            detail::store_max(m_slot->a, detail::clamp(v, *m_slot));
            if ((m_slot->flags.load(std::memory_order_relaxed) & detail::f_has_value) == 0)
            {
                m_slot->flags.fetch_or(detail::f_has_value, std::memory_order_release);
            }
        }
    }
};

class min_max : public handle_base
{
public:
    static constexpr metric_type k_type = metric_type::min_max;
    void record(std::int64_t v) noexcept
    {
        if (m_slot == nullptr)
        {
            return;
        }
        const sword x = detail::clamp(v, *m_slot);
        detail::store_min(m_slot->a, x);
        detail::store_max(m_slot->b, x);
        detail::sat_add(m_slot->count, 1, k_count_max, *m_slot);
    }
};

class histogram : public handle_base
{
public:
    static constexpr metric_type k_type = metric_type::histogram;
    // Bucket i counts values v with bounds[i-1] < v <= bounds[i] (OpenTelemetry explicit
    // bucket semantics); the last bucket counts v > bounds[last finite].
    void record(std::int64_t v) noexcept
    {
        if (m_slot == nullptr)
        {
            return;
        }
        std::uint8_t lo = 0;
        std::uint8_t hi = static_cast<std::uint8_t>(m_slot->bucket_count - 1U);
        while (lo < hi)
        {
            const auto mid = static_cast<std::uint8_t>((lo + hi) / 2U);
            if (v <= m_slot->bounds[mid])
            {
                hi = mid;
            }
            else
            {
                lo = static_cast<std::uint8_t>(mid + 1U);
            }
        }
        detail::sat_add(m_slot->buckets[lo], 1, k_count_max, *m_slot);
        detail::sat_add(m_slot->count, 1, k_count_max, *m_slot);
        detail::sat_add_signed(m_slot->a, v, *m_slot);
    }
};

struct registry_stats
{
    std::uint32_t rejected_full = 0;        // no free slot
    std::uint32_t rejected_cardinality = 0; // label set beyond the family's max_series
    std::uint32_t rejected_invalid = 0;     // malformed descriptor or identity collision
};

class registry
{
public:
    registry() noexcept = default;
    registry(const registry&) = delete;
    registry& operator=(const registry&) = delete;

    status init(metric_slot* slots, std::size_t count) noexcept;

    // Registers (or finds an identical existing) metric and binds `out` to it.
    // Returns: ok; disabled (compiled-out descriptor, `out` left invalid); invalid_argument
    // (type mismatch with H, bad bounds/labels, or identity collision with a different type);
    // no_space (registry full or cardinality cap reached).
    template <class H>
    status add(const metric_descriptor& d, H& out, std::atomic<word>* buckets = nullptr,
               std::size_t bucket_capacity = 0) noexcept
    {
        out.bind(nullptr);
        if (d.name != nullptr && d.type != H::k_type)
        {
            saturating_increment(m_rejected_invalid);
            return status::invalid_argument;
        }
        metric_slot* s = nullptr;
        const status st = add_slot(d, buckets, bucket_capacity, s);
        out.bind(s);
        return st;
    }

    [[nodiscard]] std::size_t capacity() const noexcept
    {
        return m_capacity;
    }
    // Number of claimed slots; indices [0, size()) may be passed to snapshot().
    [[nodiscard]] std::size_t size() const noexcept;
    // not_found if the index is out of range or the slot is not (yet) registered.
    status snapshot(std::size_t index, metric_snapshot& out) const noexcept;
    status find(std::uint32_t id, std::size_t& index) const noexcept;
    // Resets a metric's value, counts and saturated flag (e.g. after a delta export).
    status reset_value(std::size_t index) noexcept;
    [[nodiscard]] registry_stats stats() const noexcept;

private:
    status add_slot(const metric_descriptor& d, std::atomic<word>* buckets,
                    std::size_t bucket_capacity, metric_slot*& out) noexcept;
    static void clear(metric_slot& s) noexcept;

    metric_slot* m_slots = nullptr;
    std::size_t m_capacity = 0;
    std::atomic<std::size_t> m_used{0};
    std::atomic<std::uint32_t> m_rejected_full{0};
    std::atomic<std::uint32_t> m_rejected_cardinality{0};
    std::atomic<std::uint32_t> m_rejected_invalid{0};
};

// Rate of a monotonic counter between two snapshots, in thousandths of a unit per second.
// Returns invalid_argument if dt or frequency is 0, corrupt if the counter decreased (reset or
// wrap: the caller should restart its baseline), no_space if the result does not fit int64.
status rate_milli_per_second(std::uint64_t prev_value, std::uint64_t prev_ticks,
                             std::uint64_t cur_value, std::uint64_t cur_ticks,
                             std::uint64_t frequency_hz, std::int64_t& out) noexcept;

// Delta temporality from two cumulative snapshots of the same counter or histogram:
// out = cur - prev per count. corrupt if any count decreased (reset); invalid_argument if the
// snapshots are not of the same metric or the type has no delta (gauge, min_max, high_water).
status delta(const metric_snapshot& prev, const metric_snapshot& cur,
             metric_snapshot& out) noexcept;

} // namespace clio::metrics
