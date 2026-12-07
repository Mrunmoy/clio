// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/store.hpp"

#include "atomic_ops.hpp"
#include "clio/crash/record.hpp"

namespace clio::crash
{

namespace
{
enum word : std::size_t
{
    w_magic = 0,
    w_state = 1,
    w_capacity = 2,
    w_length = 3,
    w_sequence = 4, // copy of the record's sequence, so claim() never reads record bytes
};

constexpr std::uint32_t raw(slot_state s) noexcept
{
    return static_cast<std::uint32_t>(s);
}

std::uint32_t record_sequence(const std::uint8_t* rec) noexcept
{
    return static_cast<std::uint32_t>(rec[12]) | (static_cast<std::uint32_t>(rec[13]) << 8U) |
           (static_cast<std::uint32_t>(rec[14]) << 16U) |
           (static_cast<std::uint32_t>(rec[15]) << 24U);
}
} // namespace

std::uint32_t* emergency_store::header(std::size_t slot) const noexcept
{
    // The region and stride are 4-byte aligned (checked in attach()).
    return reinterpret_cast<std::uint32_t*>(m_base + slot * m_stride);
}

status emergency_store::attach(const store_config& cfg, boot_scan* scan) noexcept
{
    m_base = nullptr;
    const std::size_t n = static_cast<std::size_t>(cfg.cores) * cfg.slots_per_core;
    if (cfg.retained.data == nullptr || cfg.cores == 0 || cfg.cores > k_max_cores ||
        cfg.slots_per_core == 0 || (reinterpret_cast<std::uintptr_t>(cfg.retained.data) & 3U) != 0)
    {
        return status::invalid_argument;
    }
    const std::size_t stride = (cfg.retained.size / n) & ~std::size_t{3};
    if (stride < k_slot_header + k_min_record + 64U)
    {
        return status::invalid_argument;
    }
    std::size_t capacity = stride - k_slot_header;
    capacity = capacity > k_max_record ? k_max_record : capacity;

    boot_scan s{};
    std::uint32_t max_seq = 0;
    m_base = cfg.retained.data;
    m_stride = stride;
    m_capacity = capacity;
    m_slots = n;
    m_cores = cfg.cores;
    m_per_core = cfg.slots_per_core;
    for (std::size_t i = 0; i < n; ++i)
    {
        std::uint32_t* h = header(i);
        const std::uint8_t* rec = m_base + i * m_stride + k_slot_header;
        bool keep = false;
        if (h[w_magic] == k_slot_magic && h[w_capacity] == capacity)
        {
            const std::uint32_t st = h[w_state];
            if (st == raw(slot_state::empty))
            {
                continue;
            }
            record_header rh;
            if (st == raw(slot_state::capturing))
            {
                ++s.interrupted;
            }
            else if ((st == raw(slot_state::captured) || st == raw(slot_state::persisted)) &&
                     h[w_length] <= capacity && validate({rec, h[w_length]}, &rh) == status::ok &&
                     rh.length == h[w_length])
            {
                keep = true;
                h[w_sequence] = rh.sequence;
                ++(st == raw(slot_state::captured) ? s.captured : s.persisted);
                max_seq = rh.sequence > max_seq ? rh.sequence : max_seq;
            }
            else
            {
                ++s.invalid;
            }
        }
        else
        {
            ++s.invalid;
        }
        if (!keep)
        {
            h[w_magic] = k_slot_magic;
            h[w_capacity] = static_cast<std::uint32_t>(capacity);
            h[w_length] = 0;
            h[w_sequence] = 0;
            detail::store32(&h[w_state], raw(slot_state::empty));
        }
    }
    m_sequence = max_seq + 1U == 0 ? 1U : max_seq + 1U;
    if (scan != nullptr)
    {
        *scan = s;
    }
    return status::ok;
}

status emergency_store::claim(std::uint8_t core, std::size_t& slot) noexcept
{
    if (m_base == nullptr || core >= m_cores)
    {
        return status::invalid_argument;
    }
    const std::size_t first = static_cast<std::size_t>(core) * m_per_core;
    for (std::size_t i = first; i < first + m_per_core; ++i)
    {
        if (detail::cas32(&header(i)[w_state], raw(slot_state::empty), raw(slot_state::capturing)))
        {
            slot = i;
            return status::ok;
        }
    }
    // Reuse persisted slots oldest first. Bounded: at most m_per_core attempts.
    for (std::size_t attempt = 0; attempt < m_per_core; ++attempt)
    {
        std::size_t best = m_slots;
        std::uint32_t best_seq = 0;
        for (std::size_t i = first; i < first + m_per_core; ++i)
        {
            if (detail::load32(&header(i)[w_state]) != raw(slot_state::persisted))
            {
                continue;
            }
            const std::uint32_t seq = detail::load32(&header(i)[w_sequence]);
            if (best == m_slots || seq < best_seq)
            {
                best = i;
                best_seq = seq;
            }
        }
        if (best == m_slots)
        {
            break;
        }
        if (detail::cas32(&header(best)[w_state], raw(slot_state::persisted),
                          raw(slot_state::capturing)))
        {
            slot = best;
            return status::ok;
        }
    }
    return status::no_space;
}

mutable_bytes emergency_store::buffer(std::size_t slot) noexcept
{
    if (m_base == nullptr || slot >= m_slots)
    {
        return {};
    }
    return {m_base + slot * m_stride + k_slot_header, m_capacity};
}

status emergency_store::publish(std::size_t slot, std::size_t length) noexcept
{
    if (m_base == nullptr || slot >= m_slots || length > m_capacity)
    {
        return status::invalid_argument;
    }
    std::uint32_t* h = header(slot);
    const std::uint32_t st = detail::load32(&h[w_state]);
    if (st != raw(slot_state::capturing) && st != raw(slot_state::captured))
    {
        return status::busy;
    }
    detail::store32(&h[w_length], static_cast<std::uint32_t>(length));
    detail::store32(&h[w_sequence],
                    length >= k_header_size ? record_sequence(buffer(slot).data) : 0U);
    if (st == raw(slot_state::capturing) &&
        !detail::cas32(&h[w_state], raw(slot_state::capturing), raw(slot_state::captured)))
    {
        return status::busy;
    }
    return status::ok;
}

std::uint32_t emergency_store::next_sequence() noexcept
{
    return detail::fetch_add32(&m_sequence, 1U);
}

slot_state emergency_store::state(std::size_t slot) const noexcept
{
    if (m_base == nullptr || slot >= m_slots)
    {
        return slot_state::empty;
    }
    return static_cast<slot_state>(detail::load32(&header(slot)[w_state]));
}

status emergency_store::read(std::size_t slot, bytes_view& out) const noexcept
{
    const slot_state st = state(slot);
    if (st != slot_state::captured && st != slot_state::persisted)
    {
        return status::not_found;
    }
    const std::uint32_t len = detail::load32(&header(slot)[w_length]);
    if (len > m_capacity)
    {
        return status::corrupt;
    }
    const bytes_view v{m_base + slot * m_stride + k_slot_header, len};
    const status s = validate(v);
    if (s == status::ok)
    {
        out = v;
    }
    return s;
}

status emergency_store::mark_persisted(std::size_t slot) noexcept
{
    if (m_base == nullptr || slot >= m_slots)
    {
        return status::invalid_argument;
    }
    if (detail::cas32(&header(slot)[w_state], raw(slot_state::captured),
                      raw(slot_state::persisted)))
    {
        return status::ok;
    }
    return state(slot) == slot_state::persisted ? status::ok : status::busy;
}

status emergency_store::clear(std::size_t slot) noexcept
{
    if (m_base == nullptr || slot >= m_slots)
    {
        return status::invalid_argument;
    }
    std::uint32_t* st = &header(slot)[w_state];
    if (detail::cas32(st, raw(slot_state::captured), raw(slot_state::empty)) ||
        detail::cas32(st, raw(slot_state::persisted), raw(slot_state::empty)) ||
        detail::load32(st) == raw(slot_state::empty))
    {
        return status::ok;
    }
    return status::busy;
}

} // namespace clio::crash
