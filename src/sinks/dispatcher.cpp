// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/sinks/dispatcher.hpp"

namespace clio::sinks
{

namespace
{
std::uint32_t saturating_add(std::uint32_t a, std::uint32_t b) noexcept
{
    return a > 0xFFFFFFFFU - b ? 0xFFFFFFFFU : a + b;
}
} // namespace

status sink::offer(const wire::parsed_record& rec, bytes_view raw) noexcept
{
    if (!wants(rec.h))
    {
        saturating_increment(m_filtered);
        return status::disabled;
    }
    const status st = consume(rec, raw);
    switch (classify(st))
    {
        case outcome::accepted: saturating_increment(m_accepted); break;
        case outcome::filtered: saturating_increment(m_filtered); break;
        case outcome::dropped: saturating_increment(m_dropped); break;
        case outcome::failed: saturating_increment(m_failed); break;
    }
    return st;
}

status dispatcher::init(buffer::mpsc_ring& ring, const dispatcher_config& cfg) noexcept
{
    m_ring = &ring;
    m_cfg = cfg;
    m_last_loss = {};
    m_last_loss_time = 0;
    m_drains_since_loss = 0;
    m_loss_emitted_once = false;
    return status::ok;
}

status dispatcher::attach(sink& s) noexcept
{
    if (attached(s))
    {
        return status::invalid_argument;
    }
    for (auto& sl : m_slots)
    {
        std::uint32_t w = sl.word.load(std::memory_order_relaxed);
        if ((w & k_state_mask) != k_free)
        {
            continue;
        }
        if (sl.word.compare_exchange_strong(w, (w & ~k_state_mask) | k_claiming,
                                            std::memory_order_acquire, std::memory_order_relaxed))
        {
            const sink_stats st = s.stats();
            sl.seen_dropped = st.dropped;
            sl.seen_failed = st.failed;
            sl.target.store(&s, std::memory_order_relaxed);
            const std::uint32_t gen = ((w >> 8U) + 1U) << 8U;
            sl.word.store(gen | k_active, std::memory_order_release);
            return status::ok;
        }
    }
    return status::no_space;
}

status dispatcher::detach(sink& s) noexcept
{
    for (auto& sl : m_slots)
    {
        // A few retries cover a concurrent drain() toggling the slot between active and in_use.
        for (unsigned attempt = 0; attempt < 4; ++attempt)
        {
            std::uint32_t w = sl.word.load(std::memory_order_acquire);
            const std::uint32_t st = w & k_state_mask;
            if (st != k_active && st != k_in_use)
            {
                break;
            }
            if (sl.target.load(std::memory_order_acquire) != &s)
            {
                break;
            }
            if (st == k_in_use)
            {
                if (sl.word.load(std::memory_order_acquire) == w)
                {
                    return status::busy;
                }
                continue;
            }
            if (sl.word.compare_exchange_strong(w, (w & ~k_state_mask) | k_releasing,
                                                std::memory_order_acquire,
                                                std::memory_order_relaxed))
            {
                // Same generation as observed, so `target` is still &s.
                account(sl, s);
                sl.target.store(nullptr, std::memory_order_relaxed);
                sl.word.store((w & ~k_state_mask) | k_free, std::memory_order_release);
                return status::ok;
            }
        }
        // Retries exhausted while drain() kept toggling this slot: still attached, report busy.
        const std::uint32_t st = sl.word.load(std::memory_order_acquire) & k_state_mask;
        if ((st == k_active || st == k_in_use) && sl.target.load(std::memory_order_acquire) == &s)
        {
            return status::busy;
        }
    }
    return status::detached;
}

bool dispatcher::attached(const sink& s) const noexcept
{
    for (const auto& sl : m_slots)
    {
        const std::uint32_t st = sl.word.load(std::memory_order_acquire) & k_state_mask;
        if ((st == k_active || st == k_in_use) && sl.target.load(std::memory_order_acquire) == &s)
        {
            return true;
        }
    }
    return false;
}

sink* dispatcher::enter(std::size_t i) noexcept
{
    std::uint32_t w = m_slots[i].word.load(std::memory_order_relaxed);
    if ((w & k_state_mask) != k_active)
    {
        return nullptr;
    }
    if (!m_slots[i].word.compare_exchange_strong(w, (w & ~k_state_mask) | k_in_use,
                                                 std::memory_order_acquire,
                                                 std::memory_order_relaxed))
    {
        return nullptr;
    }
    return m_slots[i].target.load(std::memory_order_relaxed);
}

void dispatcher::leave(std::size_t i) noexcept
{
    const std::uint32_t w = m_slots[i].word.load(std::memory_order_relaxed);
    m_slots[i].word.store((w & ~k_state_mask) | k_active, std::memory_order_release);
}

void dispatcher::account(slot& sl, const sink& s) noexcept
{
    const sink_stats st = s.stats();
    if (st.dropped != sl.seen_dropped)
    {
        saturating_increment(m_sink_dropped, st.dropped - sl.seen_dropped);
        sl.seen_dropped = st.dropped;
    }
    if (st.failed != sl.seen_failed)
    {
        saturating_increment(m_sink_failed, st.failed - sl.seen_failed);
        sl.seen_failed = st.failed;
    }
}

std::uint32_t dispatcher::offer_all(const wire::parsed_record& rec, bytes_view raw,
                                    bool& any) noexcept
{
    std::uint32_t accepted = 0;
    any = false;
    for (std::size_t i = 0; i < CLIO_MAX_SINKS; ++i)
    {
        sink* s = enter(i);
        if (s == nullptr)
        {
            continue;
        }
        any = true;
        if (classify(s->offer(rec, raw)) == outcome::accepted)
        {
            ++accepted;
        }
        account(m_slots[i], *s);
        leave(i);
    }
    return accepted;
}

std::size_t dispatcher::drain(std::size_t max_records) noexcept
{
    if (m_ring == nullptr)
    {
        return 0;
    }
    poll();
    std::size_t n = 0;
    while (n < max_records)
    {
        const buffer::record_view v = m_ring->peek();
        if (v.data == nullptr)
        {
            break;
        }
        const bytes_view raw{v.data, v.size};
        wire::parsed_record rec{};
        if (wire::parse_record(raw, rec) != status::ok || rec.record_size != v.size)
        {
            saturating_increment(m_corrupt);
        }
        else
        {
            bool any = false;
            const std::uint32_t accepted = offer_all(rec, raw, any);
            if (!any)
            {
                saturating_increment(m_undelivered);
            }
            else if (accepted != 0)
            {
                saturating_increment(m_delivered);
            }
        }
        m_ring->pop();
        saturating_increment(m_drained);
        ++n;
    }
    maybe_emit_loss();
    return n;
}

void dispatcher::poll() noexcept
{
    for (std::size_t i = 0; i < CLIO_MAX_SINKS; ++i)
    {
        sink* s = enter(i);
        if (s == nullptr)
        {
            continue;
        }
        (void)s->poll();
        account(m_slots[i], *s);
        leave(i);
    }
}

status dispatcher::flush() noexcept
{
    status result = status::ok;
    for (std::size_t i = 0; i < CLIO_MAX_SINKS; ++i)
    {
        sink* s = enter(i);
        if (s == nullptr)
        {
            continue;
        }
        if (s->flush() != status::ok)
        {
            result = status::would_block;
        }
        account(m_slots[i], *s);
        leave(i);
    }
    return result;
}

loss_snapshot dispatcher::loss() const noexcept
{
    loss_snapshot s{};
    if (m_ring != nullptr)
    {
        const buffer::ring_stats rs = m_ring->stats();
        s[loss_counter::ring_no_space] = rs.dropped_no_space;
        s[loss_counter::ring_too_large] = rs.dropped_too_large;
        s[loss_counter::ring_aborted] = rs.aborted;
        s[loss_counter::ring_abandoned] = rs.abandoned;
    }
    s[loss_counter::sink_dropped] = saturating_add(m_sink_dropped.load(std::memory_order_relaxed),
                                                   m_undelivered.load(std::memory_order_relaxed));
    s[loss_counter::sink_failed] = m_sink_failed.load(std::memory_order_relaxed);
    return s;
}

bool dispatcher::any_attached() const noexcept
{
    for (const auto& sl : m_slots)
    {
        const std::uint32_t st = sl.word.load(std::memory_order_acquire) & k_state_mask;
        if (st == k_active || st == k_in_use)
        {
            return true;
        }
    }
    return false;
}

void dispatcher::maybe_emit_loss() noexcept
{
    // A loss record nobody can receive would itself be lost and consume a sequence number;
    // defer it until a sink is attached. Counters are cumulative, so nothing is missed.
    if (!m_cfg.emit_loss_records || !any_attached())
    {
        return;
    }
    ++m_drains_since_loss;
    loss_snapshot snap = loss();
    if (m_cfg.collect_loss != nullptr)
    {
        m_cfg.collect_loss(m_cfg.collect_ctx, snap);
    }
    if (snap == m_last_loss)
    {
        return;
    }
    if (m_loss_emitted_once && m_cfg.loss_interval != 0)
    {
        if (m_cfg.clock != nullptr && m_cfg.clock->valid())
        {
            if (m_cfg.clock->now() - m_last_loss_time < m_cfg.loss_interval)
            {
                return;
            }
        }
        else if (m_drains_since_loss < m_cfg.loss_interval)
        {
            return;
        }
    }
    (void)build_and_offer_loss(snap);
}

status dispatcher::emit_loss_now() noexcept
{
    if (!any_attached())
    {
        return status::detached;
    }
    loss_snapshot snap = loss();
    if (m_cfg.collect_loss != nullptr)
    {
        m_cfg.collect_loss(m_cfg.collect_ctx, snap);
    }
    if (snap == m_last_loss)
    {
        return status::not_found;
    }
    return build_and_offer_loss(snap);
}

status dispatcher::build_and_offer_loss(const loss_snapshot& snap) noexcept
{
    std::uint8_t buf[CLIO_MAX_EVENT_SIZE];
    wire::writer w(buf, sizeof buf);
    wire::header h{};
    h.k = wire::kind::loss;
    h.lvl = static_cast<std::uint8_t>(level::warning);
    h.sequence = m_cfg.next_sequence != nullptr ? m_cfg.next_sequence(m_cfg.sequence_ctx) : 0U;
    wire::optional_fields o{};
    if (m_cfg.clock != nullptr && m_cfg.clock->valid())
    {
        h.flags = wire::f_timestamp;
        o.timestamp = m_cfg.clock->now();
        o.clock_domain = m_cfg.clock->domain.id;
    }
    wire::write_header(w, h);
    wire::write_optional(w, h, o);
    std::uint8_t argc = 0;
    for (std::size_t id = 1; id < loss_snapshot::k_count; ++id)
    {
        if (snap.value[id] == 0)
        {
            continue;
        }
        w.u8(static_cast<std::uint8_t>(wire::tag::uint));
        w.uleb(id);
        w.u8(static_cast<std::uint8_t>(wire::tag::uint));
        w.uleb(snap.value[id]);
        argc = static_cast<std::uint8_t>(argc + 2U);
    }
    if (w.overflow())
    {
        return status::no_space;
    }
    const auto body = static_cast<std::uint16_t>(w.size() - wire::k_header_size);
    w.patch_u16(6, body);
    buf[3] = argc;
    wire::parsed_record rec{};
    const bytes_view raw{buf, w.size()};
    if (wire::parse_record(raw, rec) != status::ok)
    {
        return status::corrupt;
    }
    bool any = false;
    (void)offer_all(rec, raw, any);
    if (!any)
    {
        // Nobody to tell: keep the counters pending for the next attached sink.
        return status::detached;
    }
    m_last_loss = snap;
    m_loss_emitted_once = true;
    m_drains_since_loss = 0;
    if (m_cfg.clock != nullptr && m_cfg.clock->valid())
    {
        m_last_loss_time = o.timestamp;
    }
    saturating_increment(m_loss_records);
    return status::ok;
}

dispatcher_stats dispatcher::stats() const noexcept
{
    return {m_drained.load(std::memory_order_relaxed), m_delivered.load(std::memory_order_relaxed),
            m_undelivered.load(std::memory_order_relaxed),
            m_corrupt.load(std::memory_order_relaxed),
            m_loss_records.load(std::memory_order_relaxed)};
}

} // namespace clio::sinks
