// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Bounded multi-producer / single-consumer record ring over caller-owned memory.
//
// Contract (docs/BUFFERING.md):
// - Producers call reserve(), write exactly the reserved bytes, then commit() or abort().
// - A reservation is move-only, bound to its owning ring, and consumed by commit() or abort().
// - A record becomes visible to the consumer only after a successful commit(); the consumer
//   never observes a reserved, partially written or aborted record as valid.
// - Records are consumed in reservation order. A reservation that is never committed blocks
//   consumption of later records until the owner commits it, aborts it, or the consumer calls
//   recover_stalled() after the platform has established that the owner is gone.
// - When space is exhausted the new record is rejected (drop-newest) and counted. Low-priority
//   records may not use the last `priority_reserve` bytes, which keeps room for high-severity
//   records under overload.
// - reserve() and commit() never block and never allocate. With lock_free_sync they use bounded
//   CAS retries (detail::k_max_cas_attempts); when a critical_section is supplied via
//   ring_config::cs, reserve() brackets m_head advancement and slot-header initialization inside
//   the critical section so a preempted single-core/RTOS/ISR producer can never leave a k_empty
//   window.
//
// Memory layout: every slot (including pad slots) starts at an 8-byte aligned offset with a
// single 64-bit atomic header word:
//   bits 0..1   state (0 empty, 1 reserved, 2 committed, 3 discarded),
//   bit  2      padding,
//   bits 3..23  payload length (up to k_max_len; for pad slots, pad - 8),
//   bits 24..63 40-bit monotonic non-zero reservation generation (0 for pad slots).
// Both commit() and abort() validate the state, length, and full 40-bit generation and transition
// the state in a single 64-bit atomic compare_exchange_strong (no TOCTOU window).
// Released space is zeroed by the consumer so a header that has not yet been written reads as
// empty.

#pragma once

#include "clio/core/sync.hpp"
#include "clio/core/types.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace clio::buffer
{

struct ring_stats
{
    std::uint32_t committed = 0;
    std::uint32_t dropped_no_space = 0;
    std::uint32_t dropped_too_large = 0;
    std::uint32_t aborted = 0;
    std::uint32_t abandoned = 0;  // reservations discarded by recover_stalled() / recover_all()
    std::uint32_t high_water = 0; // maximum bytes in use
};

struct ring_config
{
    std::uint32_t priority_reserve = 0;
    const critical_section* cs = nullptr;
};

namespace detail
{
inline constexpr std::uint32_t k_header_size = 8U;
inline constexpr std::uint64_t k_state_mask = 0x3ULL;
inline constexpr std::uint64_t k_empty = 0ULL;
inline constexpr std::uint64_t k_reserved = 1ULL;
inline constexpr std::uint64_t k_committed = 2ULL;
inline constexpr std::uint64_t k_discarded = 3ULL;
inline constexpr std::uint64_t k_pad = 1ULL << 2U;
inline constexpr std::uint32_t k_len_shift = 3U;
inline constexpr std::uint64_t k_len_mask = (1ULL << 21U) - 1ULL;
inline constexpr std::uint32_t k_gen_shift = 24U;
inline constexpr std::uint64_t k_gen_mask = (1ULL << 40U) - 1ULL;
// Leaves headroom so pad - 8 always fits in 21 bits even for maximum-size payloads.
inline constexpr std::uint32_t k_max_len = (1U << 21U) - 16U;
inline constexpr std::uint32_t k_max_cas_attempts = 256U;

[[nodiscard]] constexpr std::uint32_t align8(std::uint32_t v) noexcept
{
    return (v + 7U) & ~7U;
}

[[nodiscard]] constexpr std::uint64_t make_header(std::uint64_t state, std::uint32_t len,
                                                  std::uint64_t gen, bool pad = false) noexcept
{
    return (state & k_state_mask) | (pad ? k_pad : 0ULL) |
           ((static_cast<std::uint64_t>(len) & k_len_mask) << k_len_shift) |
           ((gen & k_gen_mask) << k_gen_shift);
}

[[nodiscard]] constexpr std::uint64_t header_state(std::uint64_t hdr) noexcept
{
    return hdr & k_state_mask;
}

[[nodiscard]] constexpr bool header_is_pad(std::uint64_t hdr) noexcept
{
    return (hdr & k_pad) != 0ULL;
}

[[nodiscard]] constexpr std::uint32_t header_len(std::uint64_t hdr) noexcept
{
    return static_cast<std::uint32_t>((hdr >> k_len_shift) & k_len_mask);
}

[[nodiscard]] constexpr std::uint64_t header_gen(std::uint64_t hdr) noexcept
{
    return (hdr >> k_gen_shift) & k_gen_mask;
}

[[nodiscard]] inline std::uint64_t next_generation(std::atomic<std::uint64_t>& counter) noexcept
{
    std::uint64_t g = counter.fetch_add(1ULL, std::memory_order_relaxed) & k_gen_mask;
    if (g == 0ULL)
    {
        g = counter.fetch_add(1ULL, std::memory_order_relaxed) & k_gen_mask;
    }
    return g;
}
} // namespace detail

// Lock-free synchronisation: bounded-retry compare-and-swap on the reservation index.
struct lock_free_sync
{
    template <class F>
    static bool cas_reserve(std::atomic<std::uint32_t>& head, std::uint32_t& observed,
                            F&& compute) noexcept
    {
        observed = head.load(std::memory_order_relaxed);
        for (std::uint32_t attempt = 0; attempt < detail::k_max_cas_attempts; ++attempt)
        {
            std::uint32_t next = 0;
            if (!compute(observed, next))
            {
                const std::uint32_t fresh = head.load(std::memory_order_acquire);
                if (fresh != observed)
                {
                    observed = fresh;
                    continue;
                }
                return false;
            }
            if (head.compare_exchange_weak(observed, next, std::memory_order_acq_rel,
                                           std::memory_order_relaxed))
            {
                return true;
            }
        }
        return false;
    }

    static bool cas_state(std::uint64_t& word, std::uint64_t expected,
                          std::uint64_t desired) noexcept
    {
        std::atomic_ref<std::uint64_t> ref(word);
        return ref.compare_exchange_strong(expected, desired, std::memory_order_acq_rel,
                                           std::memory_order_acquire);
    }

    const critical_section* cs = nullptr; // unused; keeps the interface uniform
};

class mpsc_ring;

struct reservation
{
    std::uint8_t* data = nullptr;
    std::uint32_t size = 0;
    std::uint32_t offset = 0; // 8-byte aligned header offset inside the ring
    std::uint64_t gen = 0;    // 40-bit monotonic non-zero generation tag
    const mpsc_ring* owner = nullptr;

    reservation() noexcept = default;
    reservation(const reservation&) = delete;
    reservation& operator=(const reservation&) = delete;

    reservation(reservation&& other) noexcept
        : data(other.data)
        , size(other.size)
        , offset(other.offset)
        , gen(other.gen)
        , owner(other.owner)
    {
        other.reset();
    }

    // Deleted so a live reservation can never be overwritten and silently abandoned.
    reservation& operator=(reservation&&) = delete;

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return data != nullptr;
    }

private:
    friend class mpsc_ring;

    reservation(const mpsc_ring* o, std::uint8_t* d, std::uint32_t s, std::uint32_t off,
                std::uint64_t g) noexcept
        : data(d)
        , size(s)
        , offset(off)
        , gen(g)
        , owner(o)
    {
    }

    void reset() noexcept
    {
        data = nullptr;
        size = 0;
        offset = 0;
        gen = 0;
        owner = nullptr;
    }
};

struct record_view
{
    const std::uint8_t* data = nullptr;
    std::uint32_t size = 0;
};

class mpsc_ring
{
public:
    mpsc_ring() noexcept = default;
    mpsc_ring(const mpsc_ring&) = delete;
    mpsc_ring& operator=(const mpsc_ring&) = delete;

    // `memory` must be 8-byte aligned; `capacity` a power of two between 64 and 2^30.
    // The ring zeroes the memory. priority_reserve bytes are kept for high-priority records.
    // Note: m_gen is intentionally preserved across reinitialisation so stale reservations from
    // before init() can never match post-reinit slots.
    [[nodiscard]] status init(void* memory, std::uint32_t capacity,
                              std::uint32_t priority_reserve = 0,
                              const critical_section* cs = nullptr) noexcept
    {
        if (memory == nullptr || capacity < 64U || capacity > (1U << 30U) ||
            (capacity & (capacity - 1U)) != 0 ||
            (reinterpret_cast<std::uintptr_t>(memory) & 7U) != 0 || priority_reserve >= capacity)
        {
            return status::invalid_argument;
        }
        if (cs != nullptr && (cs->enter == nullptr || cs->exit == nullptr))
        {
            return status::invalid_argument;
        }
        m_mem = static_cast<std::uint8_t*>(memory);
        m_cap = capacity;
        m_mask = capacity - 1U;
        m_priority_reserve = priority_reserve;
        m_cs = cs;
        std::memset(m_mem, 0, capacity);
        m_head.store(0, std::memory_order_relaxed);
        m_tail.store(0, std::memory_order_release);
        m_consumer_tail = 0;
        m_corrupt = false;
        m_committed.store(0, std::memory_order_relaxed);
        m_dropped_no_space.store(0, std::memory_order_relaxed);
        m_dropped_too_large.store(0, std::memory_order_relaxed);
        m_aborted.store(0, std::memory_order_relaxed);
        m_abandoned.store(0, std::memory_order_relaxed);
        m_high_water.store(0, std::memory_order_relaxed);
        return status::ok;
    }

    [[nodiscard]] status init(void* memory, std::uint32_t capacity, const ring_config& cfg) noexcept
    {
        return init(memory, capacity, cfg.priority_reserve, cfg.cs);
    }

    [[nodiscard]] std::uint32_t capacity() const noexcept
    {
        return m_cap;
    }

    // Largest payload a single reservation can hold.
    [[nodiscard]] std::uint32_t max_payload() const noexcept
    {
        if (m_cap < 2U * detail::k_header_size)
        {
            return 0U;
        }
        const std::uint32_t half = m_cap / 2U - detail::k_header_size;
        return half > detail::k_max_len ? detail::k_max_len : half;
    }

    [[nodiscard]] reservation reserve(std::uint32_t len, bool high_priority = false) noexcept
    {
        if (m_mem == nullptr || len == 0)
        {
            return {};
        }
        if (len > max_payload() || len > detail::k_max_len)
        {
            saturating_increment(m_dropped_too_large);
            return {};
        }
        const std::uint32_t need = detail::align8(detail::k_header_size + len);
        const std::uint32_t limit = high_priority ? m_cap : m_cap - m_priority_reserve;
        std::uint32_t pad = 0;
        std::uint32_t pos = 0;
        auto compute = [&](std::uint32_t h, std::uint32_t& next) noexcept
        {
            const std::uint32_t t = m_tail.load(std::memory_order_acquire);
            const std::uint32_t off = h & m_mask;
            pad = (off + need > m_cap) ? m_cap - off : 0U;
            const std::uint32_t used = h - t;
            if (used > m_cap ||
                static_cast<std::uint64_t>(used) + pad + need > static_cast<std::uint64_t>(limit))
            {
                return false;
            }
            next = h + pad + need;
            return true;
        };

        std::uint32_t cs_state = 0;
        if (m_cs != nullptr)
        {
            cs_state = m_cs->enter(m_cs->ctx);
        }
        const bool ok = lock_free_sync::cas_reserve(m_head, pos, compute);
        if (!ok)
        {
            if (m_cs != nullptr)
            {
                m_cs->exit(m_cs->ctx, cs_state);
            }
            saturating_increment(m_dropped_no_space);
            return {};
        }
        if (pad != 0)
        {
            store_header(
                pos & m_mask,
                detail::make_header(detail::k_committed, pad - detail::k_header_size, 0ULL, true));
        }
        const std::uint32_t slot_pos = pos + pad;
        const std::uint32_t off = slot_pos & m_mask;
        const std::uint64_t gen = next_gen();
        store_header(off, detail::make_header(detail::k_reserved, len, gen));
        if (m_cs != nullptr)
        {
            m_cs->exit(m_cs->ctx, cs_state);
        }
        update_high_water(pos + pad + need);
        return reservation(this, m_mem + off + detail::k_header_size, len, off, gen);
    }

    // Publishes the record and consumes the reservation token.
    // Returns status::invalid_argument if `r` is empty/already consumed or belongs to a different
    // ring (leaving a foreign reservation intact). Returns status::no_space if the reservation was
    // discarded by recover_stalled() / recover_all() or invalidated by init(); the payload is then
    // lost and counted as abandoned.
    status commit(reservation& r) noexcept
    {
        if (m_mem == nullptr || !r || r.owner != this)
        {
            return status::invalid_argument;
        }
        const std::uint32_t off = r.offset;
        const std::uint32_t size = r.size;
        const std::uint64_t gen = r.gen;
        r.reset();
        if ((off & 7U) != 0U || off + detail::k_header_size > m_cap || size == 0U ||
            size > detail::k_max_len || gen == 0U || gen > detail::k_gen_mask)
        {
            return status::invalid_argument;
        }
        std::uint64_t& word = header_word(off);
        const std::uint64_t reserved = detail::make_header(detail::k_reserved, size, gen);
        const std::uint64_t committed = detail::make_header(detail::k_committed, size, gen);
        if (lock_free_sync::cas_state(word, reserved, committed))
        {
            saturating_increment(m_committed);
            return status::ok;
        }
        return status::no_space;
    }

    // Discards an uncommitted reservation and consumes the reservation token.
    // Returns status::invalid_argument if `r` is empty/already consumed or belongs to a different
    // ring (leaving a foreign reservation intact). Returns status::no_space if the reservation was
    // already recovered by recover_stalled() / recover_all() or invalidated by init().
    status abort(reservation& r) noexcept
    {
        if (m_mem == nullptr || !r || r.owner != this)
        {
            return status::invalid_argument;
        }
        const std::uint32_t off = r.offset;
        const std::uint32_t size = r.size;
        const std::uint64_t gen = r.gen;
        r.reset();
        if ((off & 7U) != 0U || off + detail::k_header_size > m_cap || size == 0U ||
            size > detail::k_max_len || gen == 0U || gen > detail::k_gen_mask)
        {
            return status::invalid_argument;
        }
        std::uint64_t& word = header_word(off);
        const std::uint64_t reserved = detail::make_header(detail::k_reserved, size, gen);
        const std::uint64_t discarded = detail::make_header(detail::k_discarded, size, gen);
        if (lock_free_sync::cas_state(word, reserved, discarded))
        {
            saturating_increment(m_aborted);
            return status::ok;
        }
        return status::no_space;
    }

    // Convenience: reserve, copy, commit.
    status write(const void* data, std::uint32_t len, bool high_priority = false) noexcept
    {
        reservation r = reserve(len, high_priority);
        if (!r)
        {
            return status::no_space;
        }
        std::memcpy(r.data, data, len);
        return commit(r);
    }

    // Consumer side (single consumer). Returns the oldest committed record, skipping padding and
    // discarded slots, or an empty view if the oldest reservation is not yet committed.
    [[nodiscard]] record_view peek() noexcept
    {
        if (m_mem == nullptr || m_corrupt)
        {
            return {};
        }
        const std::uint32_t h = m_head.load(std::memory_order_acquire);
        while (m_consumer_tail != h)
        {
            const std::uint32_t off = m_consumer_tail & m_mask;
            const std::uint64_t hdr = header_ref(off).load(std::memory_order_acquire);
            const std::uint64_t state = detail::header_state(hdr);
            const std::uint32_t len = detail::header_len(hdr);
            if (state == detail::k_empty || state == detail::k_reserved)
            {
                return {};
            }
            const bool is_pad = detail::header_is_pad(hdr);
            const std::uint32_t slot = detail::align8(detail::k_header_size + len);
            if (off + slot > m_cap || slot > h - m_consumer_tail)
            {
                // Header inconsistent with the ring geometry: memory was overwritten by
                // something outside Clio. Stop rather than read out of bounds.
                m_corrupt = true;
                return {};
            }
            if (state == detail::k_discarded || is_pad)
            {
                release_slot(off, slot, is_pad);
                continue;
            }
            return {m_mem + off + detail::k_header_size, len};
        }
        return {};
    }

    // Releases the record returned by the last peek().
    void pop() noexcept
    {
        if (m_mem == nullptr || m_corrupt)
        {
            return;
        }
        const std::uint32_t h = m_head.load(std::memory_order_acquire);
        if (m_consumer_tail == h)
        {
            return;
        }
        const std::uint32_t off = m_consumer_tail & m_mask;
        const std::uint64_t hdr = header_ref(off).load(std::memory_order_acquire);
        if (detail::header_state(hdr) != detail::k_committed || detail::header_is_pad(hdr))
        {
            return;
        }
        const std::uint32_t len = detail::header_len(hdr);
        const std::uint32_t slot = detail::align8(detail::k_header_size + len);
        if (off + slot > m_cap || slot > h - m_consumer_tail)
        {
            m_corrupt = true;
            return;
        }
        release_slot(off, slot, false);
    }

    // Discards the oldest reservation if it is still uncommitted. Call only when the platform
    // knows its producer can no longer run (terminated task, reset recovery). Returns true if a
    // reservation was discarded.
    //
    // Note on the k_empty stall window: in lock-free mode (m_cs == nullptr), if a producer died
    // after advancing m_head via CAS but before storing the k_reserved slot header, the header
    // remains k_empty and its length is unknown; recover_stalled() cannot skip a single slot in
    // that state and returns false. Call recover_all() once all producers are quiescent to reset
    // the ring. When m_cs != nullptr, reserve() holds the critical section across both steps so
    // the k_empty window cannot be observed on single-core/RTOS/ISR-preemptible targets.
    bool recover_stalled() noexcept
    {
        if (m_mem == nullptr || m_corrupt)
        {
            return false;
        }
        const std::uint32_t h = m_head.load(std::memory_order_acquire);
        if (m_consumer_tail == h)
        {
            return false;
        }
        const std::uint32_t off = m_consumer_tail & m_mask;
        std::uint64_t& word = header_word(off);
        std::atomic_ref<std::uint64_t> ref(word);
        std::uint64_t hdr = ref.load(std::memory_order_acquire);
        if (detail::header_state(hdr) != detail::k_reserved || detail::header_is_pad(hdr))
        {
            return false;
        }
        const std::uint32_t len = detail::header_len(hdr);
        const std::uint32_t slot = detail::align8(detail::k_header_size + len);
        if (off + slot > m_cap || slot > h - m_consumer_tail)
        {
            m_corrupt = true;
            return false;
        }
        const std::uint64_t discarded = (hdr & ~detail::k_state_mask) | detail::k_discarded;
        if (ref.compare_exchange_strong(hdr, discarded, std::memory_order_acq_rel))
        {
            saturating_increment(m_abandoned);
            return true;
        }
        return false;
    }

    // Quiescent recovery: discards all buffered records and resets indices and corruption state.
    // Must only be called when no producer or consumer is concurrently accessing the ring
    // (for example, to recover from the k_empty stall window or after corruption).
    // Note: m_gen is intentionally NOT reset so any stale reservation retained across
    // recover_all() cannot collide with future reservations.
    void recover_all() noexcept
    {
        if (m_mem == nullptr)
        {
            return;
        }
        if (m_consumer_tail != m_head.load(std::memory_order_acquire))
        {
            saturating_increment(m_abandoned);
        }
        std::memset(m_mem, 0, m_cap);
        m_head.store(0, std::memory_order_relaxed);
        m_tail.store(0, std::memory_order_release);
        m_consumer_tail = 0;
        m_corrupt = false;
    }

    [[nodiscard]] bool empty() const noexcept
    {
        return m_consumer_tail == m_head.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::uint32_t used_bytes() const noexcept
    {
        const std::uint32_t t = m_tail.load(std::memory_order_acquire);
        const std::uint32_t h = m_head.load(std::memory_order_acquire);
        const std::uint32_t used = h - t;
        return used > m_cap ? m_cap : used;
    }

    [[nodiscard]] bool corrupt() const noexcept
    {
        return m_corrupt;
    }

    [[nodiscard]] ring_stats stats() const noexcept
    {
        ring_stats s;
        s.committed = m_committed.load(std::memory_order_relaxed);
        s.dropped_no_space = m_dropped_no_space.load(std::memory_order_relaxed);
        s.dropped_too_large = m_dropped_too_large.load(std::memory_order_relaxed);
        s.aborted = m_aborted.load(std::memory_order_relaxed);
        s.abandoned = m_abandoned.load(std::memory_order_relaxed);
        s.high_water = m_high_water.load(std::memory_order_relaxed);
        return s;
    }

private:
    std::uint64_t next_gen() noexcept
    {
        return detail::next_generation(m_gen);
    }
    std::atomic_ref<std::uint64_t> header_ref(std::uint32_t off) noexcept
    {
        return std::atomic_ref<std::uint64_t>(header_word(off));
    }
    std::uint64_t& header_word(std::uint32_t off) noexcept
    {
        return *reinterpret_cast<std::uint64_t*>(m_mem + off);
    }
    void store_header(std::uint32_t off, std::uint64_t v) noexcept
    {
        header_ref(off).store(v, std::memory_order_release);
    }
    void release_slot(std::uint32_t off, std::uint32_t slot, bool is_pad) noexcept
    {
        if (!is_pad && slot > detail::k_header_size)
        {
            std::memset(m_mem + off + detail::k_header_size, 0, slot - detail::k_header_size);
        }
        header_ref(off).store(0ULL, std::memory_order_relaxed);
        m_consumer_tail += slot;
        m_tail.store(m_consumer_tail, std::memory_order_release);
    }
    void update_high_water(std::uint32_t new_head) noexcept
    {
        const std::uint32_t used = new_head - m_tail.load(std::memory_order_relaxed);
        std::uint32_t cur = m_high_water.load(std::memory_order_relaxed);
        for (std::uint32_t attempt = 0; attempt < detail::k_max_cas_attempts && used > cur;
             ++attempt)
        {
            if (m_high_water.compare_exchange_weak(cur, used, std::memory_order_relaxed))
            {
                return;
            }
        }
    }

    std::uint8_t* m_mem = nullptr;
    std::uint32_t m_cap = 0;
    std::uint32_t m_mask = 0;
    std::uint32_t m_priority_reserve = 0;
    const critical_section* m_cs = nullptr;
    std::atomic<std::uint32_t> m_head{0};
    std::atomic<std::uint32_t> m_tail{0};
    std::atomic<std::uint64_t> m_gen{1};
    std::uint32_t m_consumer_tail = 0;
    bool m_corrupt = false;
    std::atomic<std::uint32_t> m_committed{0};
    std::atomic<std::uint32_t> m_dropped_no_space{0};
    std::atomic<std::uint32_t> m_dropped_too_large{0};
    std::atomic<std::uint32_t> m_aborted{0};
    std::atomic<std::uint32_t> m_abandoned{0};
    std::atomic<std::uint32_t> m_high_water{0};
};

} // namespace clio::buffer
