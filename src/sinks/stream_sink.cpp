// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/sinks/stream_sink.hpp"

namespace clio::sinks
{

namespace
{
constexpr auto u8(link_state s) noexcept
{
    return static_cast<std::uint8_t>(s);
}
} // namespace

status stream_sink::init(const transport& t, void* staging, std::size_t staging_size,
                         const stream_sink_config& cfg) noexcept
{
    if (t.write == nullptr)
    {
        return status::invalid_argument;
    }
    const status st = m_queue.init(staging, staging_size, cfg.datagram);
    if (st != status::ok)
    {
        return st;
    }
    m_transport = t;
    m_cfg = cfg;
    if (m_cfg.max_writes_per_poll == 0)
    {
        m_cfg.max_writes_per_poll = 1;
    }
    m_seen_gen = m_connect_gen.load(std::memory_order_acquire);
    m_need_delimiter = false;
    m_writable_event.store(false, std::memory_order_relaxed);
    m_want_connected.store(cfg.start_connected, std::memory_order_release);
    m_state.store(cfg.start_connected ? u8(link_state::writable) : u8(link_state::disconnected),
                  std::memory_order_relaxed);
    return status::ok;
}

void stream_sink::notify_writable() noexcept
{
    m_writable_event.store(true, std::memory_order_release);
}

void stream_sink::notify_connected() noexcept
{
    m_want_connected.store(true, std::memory_order_release);
    m_connect_gen.fetch_add(1, std::memory_order_acq_rel);
}

void stream_sink::notify_disconnected() noexcept
{
    m_want_connected.store(false, std::memory_order_release);
}

void stream_sink::apply_events() noexcept
{
    const std::uint32_t gen = m_connect_gen.load(std::memory_order_acquire);
    const bool want = m_want_connected.load(std::memory_order_acquire);
    if (gen != m_seen_gen)
    {
        m_seen_gen = gen;
        saturating_increment(m_reconnects);
        if (m_queue.front_partial())
        {
            (void)m_queue.drop_front();
            saturating_increment(m_discarded_partial);
            count_dropped();
        }
        m_need_delimiter = !m_cfg.datagram && m_cfg.resync_delimiter;
        if (want)
        {
            m_writable_event.store(false, std::memory_order_relaxed);
            m_state.store(u8(link_state::writable), std::memory_order_relaxed);
        }
    }
    if (!want)
    {
        m_state.store(u8(link_state::disconnected), std::memory_order_relaxed);
        return;
    }
    const auto cur = static_cast<link_state>(m_state.load(std::memory_order_relaxed));
    if (cur == link_state::disconnected)
    {
        // Connected flag set without a new generation (start_connected race); treat as
        // writable.
        m_state.store(u8(link_state::writable), std::memory_order_relaxed);
    }
    else if (cur == link_state::waiting)
    {
        if (m_writable_event.exchange(false, std::memory_order_acq_rel) ||
            (!m_cfg.transport_notifies &&
             (m_transport.ready == nullptr || m_transport.ready(m_transport.ctx))))
        {
            m_state.store(u8(link_state::writable), std::memory_order_relaxed);
        }
    }
}

void stream_sink::pump() noexcept
{
    apply_events();
    for (std::uint16_t i = 0; i < m_cfg.max_writes_per_poll; ++i)
    {
        const std::uint8_t cur = m_state.load(std::memory_order_relaxed);
        if (cur == u8(link_state::waiting) &&
            m_writable_event.exchange(false, std::memory_order_acq_rel))
        {
            // Notified during the previous write (e.g. a FIFO drained meanwhile).
            m_state.store(u8(link_state::writable), std::memory_order_relaxed);
        }
        else if (cur != u8(link_state::writable))
        {
            return;
        }
        if (!m_want_connected.load(std::memory_order_acquire))
        {
            m_state.store(u8(link_state::disconnected), std::memory_order_relaxed);
            return;
        }
        static constexpr std::uint8_t k_delim = 0;
        const bytes_view v = m_need_delimiter ? bytes_view{&k_delim, 1} : m_queue.front();
        if (v.size == 0)
        {
            return;
        }
        if (m_transport.ready != nullptr && !m_transport.ready(m_transport.ctx))
        {
            m_state.store(u8(link_state::waiting), std::memory_order_relaxed);
            return;
        }
        // Events raised from now on (even inside write) are kept for apply_events().
        m_writable_event.store(false, std::memory_order_release);
        const std::size_t n = m_transport.write(m_transport.ctx, v.data, v.size);
        saturating_increment(m_write_calls);
        if (n == k_transport_error)
        {
            count_failed();
            if (m_need_delimiter)
            {
                m_state.store(u8(link_state::waiting), std::memory_order_relaxed);
            }
            else if (m_cfg.datagram)
            {
                // Drop the failed datagram so it does not wedge subsequent frames.
                m_queue.advance(v.size);
            }
            else
            {
                saturating_increment(m_short_writes);
                m_state.store(u8(link_state::waiting), std::memory_order_relaxed);
            }
            continue;
        }
        const std::size_t taken = n < v.size ? n : v.size;
        saturating_increment(m_bytes_written, static_cast<std::uint32_t>(taken));
        if (m_need_delimiter)
        {
            m_need_delimiter = taken == 0;
        }
        else if (m_cfg.datagram)
        {
            if (taken != 0)
            {
                if (taken != v.size)
                {
                    count_failed();
                }
                m_queue.advance(v.size);
            }
        }
        else
        {
            m_queue.advance(taken);
        }
        if (taken == 0 || (!m_cfg.datagram && taken < v.size))
        {
            saturating_increment(m_short_writes);
            m_state.store(u8(link_state::waiting), std::memory_order_relaxed);
        }
    }
}

status stream_sink::stage(const std::uint8_t* frame, std::size_t n) noexcept
{
    return m_queue.push(frame, n) ? status::ok : status::no_space;
}

status stream_sink::encode(const wire::parsed_record& rec, bytes_view raw) noexcept
{
    std::uint8_t buf[k_max_frame];
    const std::size_t n = wire::frame_record({raw.data, rec.record_size}, buf, sizeof buf);
    if (n == 0)
    {
        return status::invalid_argument;
    }
    return stage(buf, n);
}

status stream_sink::consume(const wire::parsed_record& rec, bytes_view raw) noexcept
{
    pump();
    const status st = encode(rec, raw);
    pump();
    return st;
}

status stream_sink::poll() noexcept
{
    pump();
    return status::ok;
}

status stream_sink::flush() noexcept
{
    pump();
    return (m_queue.empty() && !m_need_delimiter) ? status::ok : status::would_block;
}

stream_stats stream_sink::stream_statistics() const noexcept
{
    return {m_bytes_written.load(std::memory_order_relaxed),
            m_write_calls.load(std::memory_order_relaxed),
            m_short_writes.load(std::memory_order_relaxed),
            m_reconnects.load(std::memory_order_relaxed),
            m_discarded_partial.load(std::memory_order_relaxed)};
}

} // namespace clio::sinks
