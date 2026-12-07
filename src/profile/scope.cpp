// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/profile/scope.hpp"

namespace clio::profile
{

namespace detail
{
std::atomic<bool> g_enabled{true};
} // namespace detail

namespace
{
std::atomic<resolver_fn> g_resolver{nullptr};
std::atomic<void*> g_resolver_ctx{nullptr};
std::atomic<profiler*> g_single{nullptr};
} // namespace

void set_resolver(resolver_fn fn, void* ctx) noexcept
{
    g_resolver_ctx.store(ctx, std::memory_order_relaxed);
    g_resolver.store(fn, std::memory_order_release);
}

void install(profiler* p) noexcept
{
    g_resolver.store(nullptr, std::memory_order_relaxed);
    g_single.store(p, std::memory_order_release);
}

void set_enabled(bool on) noexcept
{
    detail::g_enabled.store(on, std::memory_order_relaxed);
}

profiler* current() noexcept
{
    const resolver_fn fn = g_resolver.load(std::memory_order_acquire);
    if (fn != nullptr)
    {
        return fn(g_resolver_ctx.load(std::memory_order_relaxed));
    }
    return g_single.load(std::memory_order_acquire);
}

} // namespace clio::profile
