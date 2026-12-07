// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Bounded multi-producer / single-consumer record ring over caller-owned memory.
//
// Contract (docs/BUFFERING.md):
// - Producers call reserve(), write exactly the reserved bytes, then commit() or abort().
// - A record becomes visible to the consumer only after a successful commit(); the consumer
//   never observes a reserved, partially written or aborted record as valid.
// - Records are consumed in reservation order. A reservation that is never committed blocks
//   consumption of later records until the owner commits it, aborts it, or the consumer calls
//   recover_stalled() after the platform has established that the owner is gone.
// - When space is exhausted the new record is rejected (drop-newest) and counted. Low-priority
//   records may not use the last `priority_reserve` bytes, which keeps room for high-severity
//   records under overload.
// - reserve() and commit() never block and never allocate. With lock_free_sync they are
//   lock-free but not wait-free: a producer retries its compare-and-swap while other producers
//   win. On a single core the retries are bounded by interrupt nesting depth.
//
// Memory layout: every slot starts at a 4-byte aligned offset with a 32-bit header
//   bits 0..1 state (0 empty, 1 reserved, 2 committed, 3 discarded), bit 2 padding,
//   bits 3..7 5-bit generation tag ((slot_pos / capacity) & 0x1F) for ABA protection,
//   bits 8..31 payload length.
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
    std::uint32_t abandoned = 0;  // reservations discarded by recover_stalled()
    std::uint32_t high_water = 0; // maximum bytes in use
};

// Lock-free synchronisation: compare-and-swap on the reservation index.
struct lock_free_sync
{
    template <class F>
    static bool cas_reserve(std::atomic<std::uint32_t>& head, std::uint32_t& observed,
                            F&& compute) noexcept
    {
        observed = head.load(std::memory_order_relaxed);
        for (;;)
        {
            std::uint32_t next = 0;
            if (!compute(observed, next))
            {
                return false;
            }
            if (head.compare_exchange_weak(observed, next, std::memory_order_acq_rel,
                                           std::memory_order_relaxed))
            {
                return true;
            }
        }
    }

    static bool cas_state(std::uint32_t& word, std::uint32_t expected,
                          std::uint32_t desired) noexcept
    {
        std::atomic_ref<std::uint32_t> ref(word);
        return ref.compare_exchange_strong(expected, desired, std::memory_order_acq_rel,
                                           std::memory_order_acquire);
    }

    critical_section* cs = nullptr; // unused; keeps the interface uniform
};

namespace detail
{
inline constexpr std::uint32_t k_state_mask = 0x3U;
inline constexpr std::uint32_t k_empty = 0U;
inline constexpr std::uint32_t k_reserved = 1U;
inline constexpr std::uint32_t k_committed = 2U;
inline constexpr std::uint32_t k_discarded = 3U;
inline constexpr std::uint32_t k_pad = 1U << 2U;
inline constexpr std::uint32_t k_gen_shift = 3U;
inline constexpr std::uint32_t k_gen_mask = 0x1FU;
inline constexpr std::uint32_t k_len_shift = 8U;
inline constexpr std::uint32_t k_max_len = (1U << 24U) - 1U;

[[nodiscard]] constexpr std::uint32_t align4(std::uint32_t v) noexcept
{
    return (v + 3U) & ~3U;
}
} // namespace detail

struct reservation
{
    std::uint8_t* data = nullptr;
    std::uint32_t size = 0;
    std::uint32_t offset = 0; // header offset inside the ring
    std::uint8_t gen = 0;     // 5-bit wrap generation tag

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return data != nullptr;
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

    // `memory` must be 4-byte aligned; `capacity` a power of two between 64 and 2^30.
    // The ring zeroes the memory. priority_reserve bytes are kept for high-priority records.
    [[nodiscard]] status init(void* memory, std::uint32_t capacity,
                              std::uint32_t priority_reserve = 0) noexcept
    {
        if (memory == nullptr || capacity < 64U || capacity > (1U << 30U) ||
            (capacity & (capacity - 1U)) != 0 ||
            (reinterpret_cast<std::uintptr_t>(memory) & 3U) != 0 || priority_reserve >= capacity)
        {
            return status::invalid_argument;
        }
        m_mem = static_cast<std::uint8_t*>(memory);
        m_cap = capacity;
        m_mask = capacity - 1U;
        m_priority_reserve = priority_reserve;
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

    [[nodiscard]] std::uint32_t capacity() const noexcept
    {
        return m_cap;
    }

    // Largest payload a single reservation can hold.
    [[nodiscard]] std::uint32_t max_payload() const noexcept
    {
        if (m_cap < 8U)
        {
            return 0U;
        }
        const std::uint32_t half = m_cap / 2U - 4U;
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
        const std::uint32_t need = detail::align4(4U + len);
        const std::uint32_t limit = high_priority ? m_cap : m_cap - m_priority_reserve;
        std::uint32_t pad = 0;
        std::uint32_t pos = 0;
        auto compute = [&](std::uint32_t h, std::uint32_t& next) noexcept
        {
            const std::uint32_t t = m_tail.load(std::memory_order_acquire);
            const std::uint32_t off = h & m_mask;
            pad = (off + need > m_cap) ? m_cap - off : 0U;
            const std::uint32_t used = h - t;
            if (used + pad + need > limit)
            {
                return false;
            }
            next = h + pad + need;
            return true;
        };
        if (!lock_free_sync::cas_reserve(m_head, pos, compute))
        {
            saturating_increment(m_dropped_no_space);
            return {};
        }
        update_high_water(pos + pad + need);
        if (pad != 0)
        {
            store_header((pos & m_mask),
                         detail::k_committed | detail::k_pad | ((pad - 4U) << detail::k_len_shift));
        }
        const std::uint32_t slot_pos = pos + pad;
        const std::uint32_t off = slot_pos & m_mask;
        const std::uint8_t gen = static_cast<std::uint8_t>((slot_pos / m_cap) & detail::k_gen_mask);
        const std::uint32_t gen_bits = static_cast<std::uint32_t>(gen) << detail::k_gen_shift;
        header_ref(off).store(detail::k_reserved | gen_bits | (len << detail::k_len_shift),
                              std::memory_order_relaxed);
        return {m_mem + off + 4U, len, off, gen};
    }

    // Publishes the record. Returns status::no_space if the reservation had been discarded by
    // recover_stalled(); the payload is then lost and counted as abandoned.
    status commit(const reservation& r) noexcept
    {
        if (!r || m_mem == nullptr || r.offset + 4U > m_cap)
        {
            return status::no_space;
        }
        std::uint32_t& word = header_word(r.offset);
        const std::uint32_t gen_bits = static_cast<std::uint32_t>(r.gen & detail::k_gen_mask)
                                       << detail::k_gen_shift;
        const std::uint32_t reserved =
            detail::k_reserved | gen_bits | (r.size << detail::k_len_shift);
        const std::uint32_t committed =
            detail::k_committed | gen_bits | (r.size << detail::k_len_shift);
        if (lock_free_sync::cas_state(word, reserved, committed))
        {
            saturating_increment(m_committed);
            return status::ok;
        }
        return status::no_space;
    }

    void abort(const reservation& r) noexcept
    {
        if (!r || m_mem == nullptr || r.offset + 4U > m_cap)
        {
            return;
        }
        std::uint32_t& word = header_word(r.offset);
        const std::uint32_t gen_bits = static_cast<std::uint32_t>(r.gen & detail::k_gen_mask)
                                       << detail::k_gen_shift;
        const std::uint32_t reserved =
            detail::k_reserved | gen_bits | (r.size << detail::k_len_shift);
        const std::uint32_t discarded =
            detail::k_discarded | gen_bits | (r.size << detail::k_len_shift);
        if (lock_free_sync::cas_state(word, reserved, discarded))
        {
            saturating_increment(m_aborted);
        }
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
            const std::uint32_t hdr = header_ref(off).load(std::memory_order_acquire);
            const std::uint32_t state = hdr & detail::k_state_mask;
            const std::uint32_t len = hdr >> detail::k_len_shift;
            if (state == detail::k_empty || state == detail::k_reserved)
            {
                return {};
            }
            const std::uint32_t slot = detail::align4(4U + len);
            if (off + slot > m_cap || slot > h - m_consumer_tail)
            {
                // Header inconsistent with the ring geometry: memory was overwritten by
                // something outside Clio. Stop rather than read out of bounds.
                m_corrupt = true;
                return {};
            }
            if (state == detail::k_discarded || (hdr & detail::k_pad) != 0)
            {
                release_slot(off, slot);
                continue;
            }
            return {m_mem + off + 4U, len};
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
        const std::uint32_t hdr = header_ref(off).load(std::memory_order_acquire);
        if ((hdr & detail::k_state_mask) != detail::k_committed || (hdr & detail::k_pad) != 0)
        {
            return;
        }
        const std::uint32_t len = hdr >> detail::k_len_shift;
        const std::uint32_t slot = detail::align4(4U + len);
        if (off + slot > m_cap || slot > h - m_consumer_tail)
        {
            m_corrupt = true;
            return;
        }
        release_slot(off, slot);
    }

    // Discards the oldest reservation if it is still uncommitted. Call only when the platform
    // knows its producer can no longer run (terminated task, reset recovery). Returns true if a
    // reservation was discarded.
    //
    // Note on the k_empty stall window: if a producer died after advancing m_head via CAS but
    // before storing the k_reserved slot header, the header remains k_empty and its length is
    // unknown; recover_stalled() cannot skip a single slot in that state and returns false.
    // Call recover_all() once all producers are quiescent to reset the ring.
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
        std::uint32_t& word = header_word(off);
        std::atomic_ref<std::uint32_t> ref(word);
        std::uint32_t hdr = ref.load(std::memory_order_acquire);
        if ((hdr & detail::k_state_mask) != detail::k_reserved)
        {
            return false;
        }
        const std::uint32_t len = hdr >> detail::k_len_shift;
        const std::uint32_t slot = detail::align4(4U + len);
        if (off + slot > m_cap || slot > h - m_consumer_tail)
        {
            m_corrupt = true;
            return false;
        }
        const std::uint32_t discarded = (hdr & ~detail::k_state_mask) | detail::k_discarded;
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
    std::atomic_ref<std::uint32_t> header_ref(std::uint32_t off) noexcept
    {
        return std::atomic_ref<std::uint32_t>(header_word(off));
    }
    std::uint32_t& header_word(std::uint32_t off) noexcept
    {
        return *reinterpret_cast<std::uint32_t*>(m_mem + off);
    }
    void store_header(std::uint32_t off, std::uint32_t v) noexcept
    {
        header_ref(off).store(v, std::memory_order_release);
    }
    void release_slot(std::uint32_t off, std::uint32_t slot) noexcept
    {
        // Zero the payload first, then the header, then publish the free space.
        std::memset(m_mem + off + 4U, 0, slot - 4U);
        header_ref(off).store(0, std::memory_order_relaxed);
        m_consumer_tail += slot;
        m_tail.store(m_consumer_tail, std::memory_order_release);
    }
    void update_high_water(std::uint32_t new_head) noexcept
    {
        const std::uint32_t used = new_head - m_tail.load(std::memory_order_relaxed);
        std::uint32_t cur = m_high_water.load(std::memory_order_relaxed);
        while (used > cur &&
               !m_high_water.compare_exchange_weak(cur, used, std::memory_order_relaxed))
        {
        }
    }

    std::uint8_t* m_mem = nullptr;
    std::uint32_t m_cap = 0;
    std::uint32_t m_mask = 0;
    std::uint32_t m_priority_reserve = 0;
    std::atomic<std::uint32_t> m_head{0};
    std::atomic<std::uint32_t> m_tail{0};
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
