// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/sinks/frame_queue.hpp"

#include <cstring>

namespace clio::sinks
{

status frame_queue::init(void* memory, std::size_t capacity, bool contiguous) noexcept
{
    if (memory == nullptr || capacity < k_frame_overhead + 1)
    {
        return status::invalid_argument;
    }
    m_mem = static_cast<std::uint8_t*>(memory);
    m_cap = capacity;
    m_contiguous = contiguous;
    reset();
    return status::ok;
}

void frame_queue::reset() noexcept
{
    m_wr = 0;
    m_rd = 0;
    m_frame_len = 0;
    m_frame_off = 0;
    m_have_frame = false;
    m_frames.store(0, std::memory_order_relaxed);
    m_unread.store(0, std::memory_order_relaxed);
    m_used.store(0, std::memory_order_release);
}

std::size_t frame_queue::free_bytes() const noexcept
{
    return m_cap - m_used.load(std::memory_order_acquire);
}

bool frame_queue::push(const std::uint8_t* data, std::size_t n) noexcept
{
    if (m_mem == nullptr || n == 0 || n > k_max_frame)
    {
        return false;
    }
    std::size_t skip = 0;
    if (m_contiguous && m_wr + k_frame_overhead + n > m_cap)
    {
        skip = m_cap - m_wr;
    }
    if (skip + n + k_frame_overhead > free_bytes())
    {
        return false;
    }
    if (skip != 0)
    {
        if (skip >= k_frame_overhead)
        {
            m_mem[m_wr] = 0;
            m_mem[m_wr + 1] = 0;
        }
        m_wr = 0;
        m_used.fetch_add(skip, std::memory_order_release);
    }
    m_mem[m_wr] = static_cast<std::uint8_t>(n);
    m_wr = wrap(m_wr + 1);
    m_mem[m_wr] = static_cast<std::uint8_t>(n >> 8U);
    m_wr = wrap(m_wr + 1);
    const std::size_t first = (m_cap - m_wr) < n ? (m_cap - m_wr) : n;
    std::memcpy(m_mem + m_wr, data, first);
    std::memcpy(m_mem, data + first, n - first);
    const std::size_t end = m_wr + n; // < 2 * m_cap because n < m_cap
    m_wr = end >= m_cap ? end - m_cap : end;
    m_used.fetch_add(n + k_frame_overhead, std::memory_order_release);
    m_unread.fetch_add(n, std::memory_order_release);
    m_frames.fetch_add(1, std::memory_order_release);
    return true;
}

bool frame_queue::load_front() noexcept
{
    if (m_have_frame)
    {
        return true;
    }
    if (m_frames.load(std::memory_order_acquire) == 0)
    {
        return false;
    }
    if (m_contiguous)
    {
        const std::size_t tail = m_cap - m_rd;
        if (tail < k_frame_overhead || (m_mem[m_rd] == 0 && m_mem[m_rd + 1] == 0))
        {
            m_rd = 0;
            m_used.fetch_sub(tail, std::memory_order_release);
        }
    }
    const std::size_t lo = m_mem[m_rd];
    const std::size_t hi = m_mem[wrap(m_rd + 1)];
    m_frame_len = lo | (hi << 8U);
    m_frame_off = 0;
    m_have_frame = true;
    return true;
}

void frame_queue::release_front() noexcept
{
    m_rd = wrap(m_rd + k_frame_overhead);
    const std::size_t end = m_rd + m_frame_len;
    m_rd = end >= m_cap ? end - m_cap : end;
    m_have_frame = false;
    m_frames.fetch_sub(1, std::memory_order_release);
    m_used.fetch_sub(m_frame_len + k_frame_overhead, std::memory_order_release);
}

bytes_view frame_queue::front() noexcept
{
    if (!load_front())
    {
        return {};
    }
    std::size_t pos = wrap(m_rd + k_frame_overhead);
    pos += m_frame_off;
    pos = pos >= m_cap ? pos - m_cap : pos;
    const std::size_t left = m_frame_len - m_frame_off;
    const std::size_t contiguous = m_cap - pos;
    return {m_mem + pos, left < contiguous ? left : contiguous};
}

void frame_queue::advance(std::size_t n) noexcept
{
    if (!load_front())
    {
        return;
    }
    const std::size_t left = m_frame_len - m_frame_off;
    const std::size_t take = n < left ? n : left;
    m_frame_off += take;
    m_unread.fetch_sub(take, std::memory_order_release);
    if (m_frame_off == m_frame_len)
    {
        release_front();
    }
}

bool frame_queue::drop_front() noexcept
{
    if (!load_front())
    {
        return false;
    }
    const std::size_t left = m_frame_len - m_frame_off;
    m_unread.fetch_sub(left, std::memory_order_release);
    release_front();
    return true;
}

std::size_t frame_queue::read(std::uint8_t* dst, std::size_t cap) noexcept
{
    std::size_t total = 0;
    while (total < cap)
    {
        const bytes_view v = front();
        if (v.size == 0)
        {
            break;
        }
        const std::size_t n = v.size < cap - total ? v.size : cap - total;
        std::memcpy(dst + total, v.data, n);
        total += n;
        advance(n);
    }
    return total;
}

} // namespace clio::sinks
