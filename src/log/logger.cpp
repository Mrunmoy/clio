// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/log/logger.hpp"

namespace clio::log
{

namespace
{
std::atomic<logger*> g_logger{nullptr};
std::atomic<filter*> g_filter{nullptr};
std::atomic<std::uint32_t> g_no_logger{0};
} // namespace

status emit_session(logger& l, bytes_view build_id, std::uint64_t boot_id,
                    const clock_domain* domains, std::size_t domain_count) noexcept
{
    if ((build_id.size != 0 && build_id.data == nullptr) ||
        (domain_count != 0 && domains == nullptr))
    {
        return status::invalid_argument;
    }
    std::uint8_t buf[CLIO_MAX_EVENT_SIZE];
    wire::writer w(buf, sizeof buf);
    auto put_u = [&](std::uint64_t v)
    {
        w.u8(static_cast<std::uint8_t>(wire::tag::uint));
        w.uleb(v);
    };
    const std::size_t id_len = build_id.size > 32 ? 32 : build_id.size;
    put_u(wire::k_format_version);
    w.u8(static_cast<std::uint8_t>(wire::tag::bytes));
    w.uleb(id_len);
    w.raw(build_id.data, id_len);
    put_u(boot_id);
    std::size_t argc = 3;
    for (std::size_t i = 0; i < domain_count && argc + 6 <= 255; ++i)
    {
        const clock_domain& d = domains[i];
        put_u(d.id);
        put_u(static_cast<std::uint8_t>(d.kind));
        put_u(static_cast<std::uint8_t>(d.sync));
        put_u(d.counter_bits);
        put_u(d.frequency_hz);
        put_u(d.uncertainty_ns);
        argc += 6;
    }
    if (w.overflow())
    {
        return status::invalid_argument;
    }
    wire::header h{};
    h.k = wire::kind::session;
    h.lvl = static_cast<std::uint8_t>(level::notice);
    return l.emit_raw(h, buf, w.size(), static_cast<std::uint8_t>(argc));
}

void install(logger* l) noexcept
{
    g_logger.store(l, std::memory_order_release);
}

logger* installed() noexcept
{
    return g_logger.load(std::memory_order_acquire);
}

std::uint32_t dropped_without_logger() noexcept
{
    return g_no_logger.load(std::memory_order_relaxed);
}

void install_filter(filter* f) noexcept
{
    g_filter.store(f, std::memory_order_release);
}

filter* installed_filter() noexcept
{
    return g_filter.load(std::memory_order_acquire);
}

namespace detail
{
void count_no_logger() noexcept
{
    saturating_increment(g_no_logger);
}
} // namespace detail

} // namespace clio::log
