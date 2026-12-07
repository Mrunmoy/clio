// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/distributed/trace_context.hpp"

namespace clio::distributed
{

namespace
{
bool any_nonzero(const std::uint8_t* b, std::size_t n) noexcept
{
    std::uint8_t acc = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        acc = static_cast<std::uint8_t>(acc | b[i]);
    }
    return acc != 0;
}

status fill_nonzero(const random_source& rng, std::uint8_t* dst, std::size_t n) noexcept
{
    if (rng.fill == nullptr)
    {
        return status::unsupported;
    }
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const status st = rng.fill(rng.ctx, dst, n);
        if (st != status::ok)
        {
            return st;
        }
        if (any_nonzero(dst, n))
        {
            return status::ok;
        }
    }
    return status::corrupt;
}
} // namespace

bool trace_id::valid() const noexcept
{
    return any_nonzero(bytes, sizeof bytes);
}

bool span_id::valid() const noexcept
{
    return any_nonzero(bytes, sizeof bytes);
}

std::uint64_t span_id::value() const noexcept
{
    std::uint64_t v = 0;
    for (std::uint8_t b : bytes)
    {
        v = (v << 8U) | b;
    }
    return v;
}

span_id span_id::from_value(std::uint64_t v) noexcept
{
    span_id s;
    for (int i = 7; i >= 0; --i)
    {
        s.bytes[i] = static_cast<std::uint8_t>(v);
        v >>= 8U;
    }
    return s;
}

status generate(const random_source& rng, trace_id& out) noexcept
{
    trace_id t;
    const status st = fill_nonzero(rng, t.bytes, sizeof t.bytes);
    if (st == status::ok)
    {
        out = t;
    }
    return st;
}

status generate(const random_source& rng, span_id& out) noexcept
{
    span_id s;
    const status st = fill_nonzero(rng, s.bytes, sizeof s.bytes);
    if (st == status::ok)
    {
        out = s;
    }
    return st;
}

status start_root(const random_source& rng, bool sampled, span_context& out) noexcept
{
    span_context c;
    status st = generate(rng, c.trace);
    if (st == status::ok)
    {
        st = generate(rng, c.span);
    }
    if (st != status::ok)
    {
        return st;
    }
    c.flags = sampled ? k_flag_sampled : std::uint8_t{0};
    out = c;
    return status::ok;
}

status start_child(const random_source& rng, const span_context& parent, span_context& out) noexcept
{
    if (!parent.valid())
    {
        return status::invalid_argument;
    }
    span_context c;
    c.trace = parent.trace;
    c.parent = parent.span;
    c.flags = static_cast<std::uint8_t>(parent.flags & k_known_flags);
    // A new span id must differ from the parent's.
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const status st = generate(rng, c.span);
        if (st != status::ok)
        {
            return st;
        }
        if (!(c.span == parent.span))
        {
            out = c;
            return status::ok;
        }
    }
    return status::corrupt;
}

status make_session(const random_source& rng, const std::uint8_t* device_id, std::size_t len,
                    std::uint64_t boot_counter, session_identity& out) noexcept
{
    if (len > sizeof out.device_id || (len != 0 && device_id == nullptr))
    {
        return status::invalid_argument;
    }
    session_identity s;
    for (std::size_t i = 0; i < len; ++i)
    {
        s.device_id[i] = device_id[i];
    }
    s.device_id_len = static_cast<std::uint8_t>(len);
    s.boot_id = boot_counter;
    const status st = generate(rng, s.session_id);
    if (st != status::ok)
    {
        return st;
    }
    out = s;
    return status::ok;
}

} // namespace clio::distributed
