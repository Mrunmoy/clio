// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Bounded single-producer / single-consumer queue of byte frames over caller-owned memory.
//
// Each frame is stored as a u16 little-endian length followed by its bytes; storage wraps byte
// by byte, so any capacity works. In contiguous mode a frame never wraps (the producer skips the
// tail of the buffer, marked by a zero length), so front() always returns a whole frame, which
// datagram transports need. The producer only pushes whole frames (all or nothing). The
// consumer may take a frame in pieces (partial transport writes) and may discard the rest of a
// partly taken frame. Producer and consumer may run in different contexts (one each); all
// operations are wait-free and O(frame length).

#pragma once

#include "clio/core/types.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace clio::sinks
{

class frame_queue
{
public:
    static constexpr std::size_t k_frame_overhead = 2;
    static constexpr std::size_t k_max_frame = 0xFFFFU;

    frame_queue() noexcept = default;
    frame_queue(const frame_queue&) = delete;
    frame_queue& operator=(const frame_queue&) = delete;

    // Not thread-safe; call before producer and consumer start.
    [[nodiscard]] status init(void* memory, std::size_t capacity, bool contiguous = false) noexcept;
    void reset() noexcept;

    // Producer. Returns false (queue unchanged) if the frame does not fit.
    [[nodiscard]] bool push(const std::uint8_t* data, std::size_t n) noexcept;
    [[nodiscard]] std::size_t free_bytes() const noexcept;

    // Consumer. Contiguous unread bytes of the oldest frame (empty when the queue is empty).
    [[nodiscard]] bytes_view front() noexcept;
    // Marks n bytes of front() as taken; releases the frame when it is complete.
    void advance(std::size_t n) noexcept;
    // True when part of the oldest frame has been taken already.
    [[nodiscard]] bool front_partial() const noexcept
    {
        return m_have_frame && m_frame_off != 0;
    }
    // Releases the oldest frame whatever has been taken of it. Returns false if empty.
    bool drop_front() noexcept;
    // Copies up to cap bytes across frame boundaries. Returns bytes copied.
    std::size_t read(std::uint8_t* dst, std::size_t cap) noexcept;

    [[nodiscard]] std::size_t used_bytes() const noexcept
    {
        return m_used.load(std::memory_order_acquire);
    }
    // Payload bytes not yet taken. Consumer context only.
    [[nodiscard]] std::size_t unread_bytes() const noexcept
    {
        return used_bytes() - frames() * k_frame_overhead - (m_have_frame ? m_frame_off : 0U);
    }
    [[nodiscard]] std::size_t frames() const noexcept
    {
        return m_frames.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool empty() const noexcept
    {
        return frames() == 0;
    }
    [[nodiscard]] std::size_t capacity() const noexcept
    {
        return m_cap;
    }

private:
    bool load_front() noexcept;
    void release_front() noexcept;
    [[nodiscard]] std::size_t wrap(std::size_t i) const noexcept
    {
        return i >= m_cap ? i - m_cap : i;
    }

    std::uint8_t* m_mem = nullptr;
    std::size_t m_cap = 0;
    bool m_contiguous = false;
    std::atomic<std::size_t> m_used{0};
    std::atomic<std::size_t> m_frames{0};
    // Producer state.
    std::size_t m_wr = 0;
    // Consumer state.
    std::size_t m_rd = 0;
    std::size_t m_frame_len = 0;
    std::size_t m_frame_off = 0;
    bool m_have_frame = false;
};

} // namespace clio::sinks
