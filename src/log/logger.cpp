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
