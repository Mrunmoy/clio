// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/distributed/clock_order.hpp"

namespace clio::distributed
{

namespace
{
bool usable_sync(sync_state s) noexcept
{
    return s == sync_state::synchronised || s == sync_state::holdover;
}
} // namespace

std::uint32_t effective_uncertainty(const clock_domain& d) noexcept
{
    return usable_sync(d.sync) ? d.uncertainty_ns : k_uncertainty_unknown;
}

status to_estimate(const clock_domain& d, std::uint64_t clock_key, std::uint64_t ticks,
                   time_estimate& out) noexcept
{
    time_estimate e;
    e.clock_key = clock_key;
    e.domain_id = d.id;
    e.kind = d.kind;
    e.sync = d.sync;
    e.uncertainty_ns = effective_uncertainty(d);
    std::uint64_t ns = 0;
    if (d.kind == clock_kind::realtime_unix)
    {
        ns = ticks;
    }
    else
    {
        if (d.frequency_hz == 0)
        {
            return status::unsupported;
        }
        // ticks * 1e9 / f without overflow: whole seconds and remainder separately.
        const std::uint64_t secs = ticks / d.frequency_hz;
        const std::uint64_t rem = ticks % d.frequency_hz;
        std::uint64_t whole = 0;
        std::uint64_t part = 0;
        if (__builtin_mul_overflow(secs, std::uint64_t{1000000000U}, &whole) ||
            __builtin_mul_overflow(rem, std::uint64_t{1000000000U}, &part) ||
            __builtin_add_overflow(whole, part / d.frequency_hz, &ns))
        {
            return status::no_space;
        }
    }
    if (ns > static_cast<std::uint64_t>(INT64_MAX))
    {
        return status::no_space;
    }
    e.ns = static_cast<std::int64_t>(ns);
    out = e;
    return status::ok;
}

order compare(const time_estimate& a, const time_estimate& b) noexcept
{
    if (a.clock_key == b.clock_key && a.domain_id == b.domain_id)
    {
        if (a.ns < b.ns)
        {
            return order::before;
        }
        if (a.ns > b.ns)
        {
            return order::after;
        }
        return order::concurrent_unknown;
    }
    if (a.kind != clock_kind::realtime_unix || b.kind != clock_kind::realtime_unix ||
        !usable_sync(a.sync) || !usable_sync(b.sync) || a.uncertainty_ns == k_uncertainty_unknown ||
        b.uncertainty_ns == k_uncertainty_unknown)
    {
        return order::concurrent_unknown;
    }
    // Intervals in 128-bit-free arithmetic: a_hi < b_lo  <=>  a.ns + ua < b.ns - ub
    //                                         <=>  a.ns - b.ns < -(ua + ub)
    const std::int64_t bound = static_cast<std::int64_t>(a.uncertainty_ns) + b.uncertainty_ns;
    std::int64_t diff = 0;
    if (__builtin_sub_overflow(a.ns, b.ns, &diff))
    {
        // |a - b| exceeds int64 range, far beyond any 32-bit uncertainty: the sign decides.
        return a.ns < b.ns ? order::before : order::after;
    }
    if (diff < -bound)
    {
        return order::before;
    }
    if (diff > bound)
    {
        return order::after;
    }
    return order::concurrent_unknown;
}

} // namespace clio::distributed
