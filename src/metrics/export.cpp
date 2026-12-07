// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/metrics/export.hpp"

namespace clio::metrics
{

namespace
{
void put_u(wire::writer& w, std::uint64_t v) noexcept
{
    w.u8(static_cast<std::uint8_t>(wire::tag::uint));
    w.uleb(v);
}
void put_i(wire::writer& w, std::int64_t v) noexcept
{
    w.u8(static_cast<std::uint8_t>(wire::tag::sint));
    w.sleb_zigzag(v);
}
} // namespace

status encode_payload(const metric_snapshot& s, std::uint8_t* out, std::size_t cap,
                      std::size_t& len, std::uint8_t& argc) noexcept
{
    wire::writer w(out, cap);
    put_u(w, static_cast<std::uint64_t>(s.type));
    std::size_t n = 1;
    switch (s.type)
    {
        case metric_type::counter:
        case metric_type::up_down:
        case metric_type::gauge:
        case metric_type::high_water:
            put_i(w, s.value);
            put_u(w, s.flags & f_saturated);
            n += 2;
            break;
        case metric_type::min_max:
            put_i(w, s.min);
            put_i(w, s.max);
            put_u(w, s.count);
            n += 3;
            break;
        case metric_type::histogram:
            if (s.bucket_count > CLIO_METRICS_MAX_BUCKETS)
            {
                return status::invalid_argument;
            }
            put_u(w, s.count);
            put_i(w, s.sum);
            put_u(w, s.bucket_count);
            n += 3;
            for (std::uint8_t i = 0; i < s.bucket_count; ++i)
            {
                put_i(w, s.bounds[i]);
                put_u(w, s.buckets[i]);
                n += 2;
            }
            break;
        default: return status::invalid_argument;
    }
    if (w.overflow() || n > 255U)
    {
        return status::no_space;
    }
    len = w.size();
    argc = static_cast<std::uint8_t>(n);
    return status::ok;
}

status export_metric(log::logger& l, const metric_snapshot& s) noexcept
{
    std::uint8_t buf[CLIO_MAX_EVENT_SIZE];
    std::size_t len = 0;
    std::uint8_t argc = 0;
    const status st = encode_payload(s, buf, sizeof buf, len, argc);
    if (st != status::ok)
    {
        return st;
    }
    wire::header h{};
    h.k = wire::kind::metric;
    h.lvl = k_metric_level;
    h.module = s.module_id;
    h.event_id = s.id;
    return l.emit_raw(h, buf, len, argc);
}

export_result export_all(log::logger& l, const registry& r) noexcept
{
    export_result res;
    const std::size_t n = r.size();
    for (std::size_t i = 0; i < n; ++i)
    {
        metric_snapshot s;
        if (r.snapshot(i, s) != status::ok)
        {
            continue;
        }
        if (::clio::ok(export_metric(l, s)))
        {
            ++res.exported;
        }
        else
        {
            ++res.failed;
        }
    }
    return res;
}

status periodic_exporter::init(const registry& r, log::logger& l,
                               std::uint64_t interval_ticks) noexcept
{
    if (interval_ticks == 0)
    {
        return status::invalid_argument;
    }
    m_registry = &r;
    m_logger = &l;
    m_interval = interval_ticks;
    m_started = false;
    return status::ok;
}

status periodic_exporter::poll(std::uint64_t now, export_result* result) noexcept
{
    if (m_registry == nullptr)
    {
        return status::detached;
    }
    if (m_started && now - m_last < m_interval)
    {
        return status::disabled;
    }
    m_started = true;
    m_last = now;
    const export_result r = export_all(*m_logger, *m_registry);
    if (result != nullptr)
    {
        *result = r;
    }
    return r.failed == 0 ? status::ok : status::no_space;
}

} // namespace clio::metrics
