// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/metrics/registry.hpp"

namespace clio::metrics
{

namespace
{

constexpr std::uint8_t k_metric_kind = static_cast<std::uint8_t>(wire::kind::metric);

std::uint32_t hash_str(const char* s, std::uint32_t h) noexcept
{
    return fnv1a(s, cstr_len(s), h);
}

bool label_text_ok(const char* s) noexcept
{
    if (s == nullptr || *s == '\0')
    {
        return false;
    }
    for (; *s != '\0'; ++s)
    {
        const char c = *s;
        if (c == ',' || c == '=' || c == '{' || c == '}')
        {
            return false;
        }
    }
    return true;
}

std::uint32_t family_of(const metric_descriptor& d) noexcept
{
    std::uint32_t h = hash_str(d.module, k_fnv_offset);
    h = fnv1a_byte(0, h);
    return hash_str(d.name, h);
}

std::uint8_t bucket_count_of(const metric_descriptor& d) noexcept
{
    return d.type == metric_type::histogram ? static_cast<std::uint8_t>(d.bound_count + 1U) : 0U;
}

} // namespace

std::size_t metric_signature(metric_type t, std::uint8_t bucket_count, char* out,
                             std::size_t cap) noexcept
{
    const char* fixed = nullptr;
    switch (t)
    {
        case metric_type::counter:
        case metric_type::up_down:
        case metric_type::gauge:
        case metric_type::high_water: fixed = "uiu"; break;
        case metric_type::min_max: fixed = "uiiu"; break;
        case metric_type::histogram: fixed = "uuiu"; break;
        default: return 0;
    }
    const std::size_t n = cstr_len(fixed);
    const std::size_t pairs = t == metric_type::histogram ? bucket_count : 0U;
    const std::size_t total = n + 2U * pairs;
    if (total + 1U > cap)
    {
        return 0;
    }
    for (std::size_t i = 0; i < n; ++i)
    {
        out[i] = fixed[i];
    }
    for (std::size_t i = 0; i < pairs; ++i)
    {
        out[n + 2U * i] = 'i';
        out[n + 2U * i + 1U] = 'u';
    }
    out[total] = '\0';
    return total;
}

std::uint32_t metric_identity(const metric_descriptor& d) noexcept
{
    char sig[4 + 2 * CLIO_METRICS_MAX_BUCKETS + 1];
    const std::size_t n = metric_signature(d.type, bucket_count_of(d), sig, sizeof sig);
    std::uint32_t h = k_fnv_offset;
    h = fnv1a_byte(k_metric_kind, h);
    h = fnv1a_byte(k_metric_level, h);
    h = hash_str(d.module, h);
    h = fnv1a_byte(0, h);
    h = hash_str(d.name, h);
    if (d.label_count != 0)
    {
        h = fnv1a_byte('{', h);
        for (std::uint8_t i = 0; i < d.label_count; ++i)
        {
            if (i != 0)
            {
                h = fnv1a_byte(',', h);
            }
            h = hash_str(d.labels[i].key, h);
            h = fnv1a_byte('=', h);
            h = hash_str(d.labels[i].value, h);
        }
        h = fnv1a_byte('}', h);
    }
    h = fnv1a_byte(0, h);
    return fnv1a(sig, n, h);
}

status registry::init(metric_slot* slots, std::size_t count) noexcept
{
    if (slots == nullptr || count == 0)
    {
        return status::invalid_argument;
    }
    m_slots = slots;
    m_capacity = count;
    for (std::size_t i = 0; i < count; ++i)
    {
        slots[i].state.store(detail::k_free, std::memory_order_relaxed);
    }
    m_used.store(0, std::memory_order_release);
    return status::ok;
}

std::size_t registry::size() const noexcept
{
    const std::size_t n = m_used.load(std::memory_order_acquire);
    return n < m_capacity ? n : m_capacity;
}

void registry::clear(metric_slot& s) noexcept
{
    s.flags.store(0, std::memory_order_relaxed);
    s.count.store(0, std::memory_order_relaxed);
    if (s.type == metric_type::min_max)
    {
        s.a.store(std::numeric_limits<sword>::max(), std::memory_order_relaxed);
        s.b.store(std::numeric_limits<sword>::min(), std::memory_order_relaxed);
    }
    else if (s.type == metric_type::high_water)
    {
        s.a.store(std::numeric_limits<sword>::min(), std::memory_order_relaxed);
    }
    else
    {
        s.a.store(0, std::memory_order_relaxed);
        s.b.store(0, std::memory_order_relaxed);
    }
    for (std::uint8_t i = 0; i < s.bucket_count; ++i)
    {
        s.buckets[i].store(0, std::memory_order_relaxed);
    }
}

status registry::add_slot(const metric_descriptor& d, std::atomic<word>* buckets,
                          std::size_t bucket_capacity, metric_slot*& out) noexcept
{
    out = nullptr;
    if (d.name == nullptr)
    {
        return status::disabled;
    }
    if (m_slots == nullptr)
    {
        return status::detached;
    }
    bool valid = *d.name != '\0' && d.module != nullptr && d.unit != nullptr &&
                 d.label_count <= CLIO_METRICS_MAX_LABELS &&
                 (d.label_count == 0 || d.labels != nullptr) && d.max_series >= 1;
    for (std::uint8_t i = 0; valid && i < d.label_count; ++i)
    {
        valid = label_text_ok(d.labels[i].key) && label_text_ok(d.labels[i].value);
    }
    if (valid && d.type == metric_type::histogram)
    {
        const std::size_t nb = std::size_t{d.bound_count} + 1U;
        valid = d.bounds != nullptr && d.bound_count >= 1 && nb <= CLIO_METRICS_MAX_BUCKETS &&
                buckets != nullptr && bucket_capacity >= nb;
        for (std::uint8_t i = 0; valid && i < d.bound_count; ++i)
        {
            valid = d.bounds[i] != std::numeric_limits<std::int64_t>::max() &&
                    (i == 0 || d.bounds[i - 1U] < d.bounds[i]);
        }
    }
    if (valid && (d.type < metric_type::counter || d.type > metric_type::high_water))
    {
        valid = false;
    }
    if (!valid)
    {
        saturating_increment(m_rejected_invalid);
        return status::invalid_argument;
    }
    const std::uint32_t id = d.id != 0 ? d.id : metric_identity(d);
    const std::uint32_t family = family_of(d);
    std::size_t series = 0;
    const std::size_t used = size();
    for (std::size_t i = 0; i < used; ++i)
    {
        metric_slot& s = m_slots[i];
        if (s.state.load(std::memory_order_acquire) != detail::k_ready)
        {
            continue;
        }
        if (s.id == id)
        {
            if (s.type != d.type || s.bucket_count != bucket_count_of(d))
            {
                saturating_increment(m_rejected_invalid);
                return status::invalid_argument;
            }
            out = &s;
            return status::ok;
        }
        if (s.family == family)
        {
            ++series;
        }
    }
    if (series >= d.max_series)
    {
        saturating_increment(m_rejected_cardinality);
        return status::no_space;
    }
    std::size_t idx = m_used.load(std::memory_order_relaxed);
    do
    {
        if (idx >= m_capacity)
        {
            saturating_increment(m_rejected_full);
            return status::no_space;
        }
    } while (!m_used.compare_exchange_weak(idx, idx + 1U, std::memory_order_acq_rel,
                                           std::memory_order_relaxed));
    metric_slot& s = m_slots[idx];
    s.state.store(detail::k_claiming, std::memory_order_relaxed);
    s.type = d.type;
    s.policy = d.type == metric_type::counter ? d.policy : overflow_policy::saturate;
    s.bucket_count = bucket_count_of(d);
    s.module_id = d.module_id != 0 ? d.module_id : module_id(d.module);
    s.max_series = d.max_series;
    s.id = id;
    s.family = family;
    s.name = d.name;
    s.unit = d.unit;
    s.bounds = d.bounds;
    s.buckets = d.type == metric_type::histogram ? buckets : nullptr;
    clear(s);
    s.state.store(detail::k_ready, std::memory_order_release);
    out = &s;
    return status::ok;
}

status registry::snapshot(std::size_t index, metric_snapshot& out) const noexcept
{
    if (index >= size())
    {
        return status::not_found;
    }
    const metric_slot& s = m_slots[index];
    if (s.state.load(std::memory_order_acquire) != detail::k_ready)
    {
        return status::not_found;
    }
    out = metric_snapshot{};
    out.id = s.id;
    out.module_id = s.module_id;
    out.type = s.type;
    out.name = s.name;
    out.unit = s.unit;
    const std::uint8_t raw_flags = s.flags.load(std::memory_order_acquire);
    out.flags = raw_flags & f_saturated;
    switch (s.type)
    {
        case metric_type::counter:
            out.value = static_cast<std::int64_t>(s.count.load(std::memory_order_relaxed));
            break;
        case metric_type::up_down:
        case metric_type::gauge: out.value = s.a.load(std::memory_order_relaxed); break;
        case metric_type::high_water:
            out.value =
                (raw_flags & detail::f_has_value) != 0 ? s.a.load(std::memory_order_relaxed) : 0;
            break;
        case metric_type::min_max:
            out.count = s.count.load(std::memory_order_relaxed);
            if (out.count != 0)
            {
                out.min = s.a.load(std::memory_order_relaxed);
                out.max = s.b.load(std::memory_order_relaxed);
            }
            break;
        case metric_type::histogram:
            out.count = s.count.load(std::memory_order_relaxed);
            out.sum = s.a.load(std::memory_order_relaxed);
            out.bucket_count = s.bucket_count;
            for (std::uint8_t i = 0; i < s.bucket_count; ++i)
            {
                out.bounds[i] = i + 1U < s.bucket_count ? s.bounds[i]
                                                        : std::numeric_limits<std::int64_t>::max();
                out.buckets[i] = s.buckets[i].load(std::memory_order_relaxed);
            }
            break;
    }
    return status::ok;
}

status registry::find(std::uint32_t id, std::size_t& index) const noexcept
{
    const std::size_t n = size();
    for (std::size_t i = 0; i < n; ++i)
    {
        if (m_slots[i].state.load(std::memory_order_acquire) == detail::k_ready &&
            m_slots[i].id == id)
        {
            index = i;
            return status::ok;
        }
    }
    return status::not_found;
}

status registry::reset_value(std::size_t index) noexcept
{
    if (index >= size() || m_slots[index].state.load(std::memory_order_acquire) != detail::k_ready)
    {
        return status::not_found;
    }
    clear(m_slots[index]);
    return status::ok;
}

registry_stats registry::stats() const noexcept
{
    return {m_rejected_full.load(std::memory_order_relaxed),
            m_rejected_cardinality.load(std::memory_order_relaxed),
            m_rejected_invalid.load(std::memory_order_relaxed)};
}

status rate_milli_per_second(std::uint64_t prev_value, std::uint64_t prev_ticks,
                             std::uint64_t cur_value, std::uint64_t cur_ticks,
                             std::uint64_t frequency_hz, std::int64_t& out) noexcept
{
    if (cur_ticks <= prev_ticks || frequency_hz == 0)
    {
        return status::invalid_argument;
    }
    if (cur_value < prev_value)
    {
        return status::corrupt;
    }
    const std::uint64_t dv = cur_value - prev_value;
    const std::uint64_t dt = cur_ticks - prev_ticks;
    // rate = dv * frequency * 1000 / dt, computed as q*f*1000 + r*f*1000/dt with q, r = dv / dt.
    const std::uint64_t q = dv / dt;
    const std::uint64_t r = dv % dt;
    std::uint64_t f1000 = 0;
    std::uint64_t whole = 0;
    if (__builtin_mul_overflow(frequency_hz, std::uint64_t{1000}, &f1000) ||
        __builtin_mul_overflow(q, f1000, &whole))
    {
        return status::no_space;
    }
    // frac = floor(r * f1000 / dt) by shift-and-subtract; r < dt, so the remainder stays below
    // 3 * dt, which fits while dt <= 2^62 (146 years at 1 GHz).
    if (dt > (std::uint64_t{1} << 62U))
    {
        return status::no_space;
    }
    std::uint64_t frac = 0;
    std::uint64_t rem = 0;
    for (int bit = 63; bit >= 0; --bit)
    {
        rem <<= 1U;
        frac <<= 1U;
        if (((f1000 >> static_cast<unsigned>(bit)) & 1U) != 0)
        {
            rem += r;
        }
        while (rem >= dt)
        {
            rem -= dt;
            ++frac;
        }
    }
    std::uint64_t total = 0;
    if (__builtin_add_overflow(whole, frac, &total) ||
        total > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    {
        return status::no_space;
    }
    out = static_cast<std::int64_t>(total);
    return status::ok;
}

status delta(const metric_snapshot& prev, const metric_snapshot& cur, metric_snapshot& out) noexcept
{
    if (prev.id != cur.id || prev.type != cur.type || prev.bucket_count != cur.bucket_count)
    {
        return status::invalid_argument;
    }
    out = cur;
    switch (cur.type)
    {
        case metric_type::counter:
            if (cur.value < prev.value)
            {
                return status::corrupt;
            }
            out.value = cur.value - prev.value;
            return status::ok;
        case metric_type::up_down:
            return __builtin_sub_overflow(cur.value, prev.value, &out.value) ? status::no_space
                                                                             : status::ok;
        case metric_type::histogram:
            if (cur.bucket_count > CLIO_METRICS_MAX_BUCKETS)
            {
                return status::invalid_argument;
            }
            if (cur.count < prev.count)
            {
                return status::corrupt;
            }
            out.count = cur.count - prev.count;
            if (__builtin_sub_overflow(cur.sum, prev.sum, &out.sum))
            {
                return status::no_space;
            }
            for (std::uint8_t i = 0; i < cur.bucket_count; ++i)
            {
                if (cur.buckets[i] < prev.buckets[i])
                {
                    return status::corrupt;
                }
                out.buckets[i] = cur.buckets[i] - prev.buckets[i];
            }
            return status::ok;
        default: return status::invalid_argument;
    }
}

} // namespace clio::metrics
