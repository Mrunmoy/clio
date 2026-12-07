// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Synchronisation policies for shared state.
//
// lock_free_policy uses std::atomic read-modify-write operations and requires native atomics
// (ARMv7-M LDREX/STREX, ARMv7-A, AArch64, x86-64). critical_section_policy calls an injected
// enter/exit pair around a few constant-time instructions; it is the policy for ARMv6-M
// (Cortex-M0/M0+), which has no compare-and-swap. Neither policy ever spins on a lock.

#pragma once

#include <atomic>
#include <cstdint>

namespace clio
{

struct critical_section
{
    // enter returns an opaque state (e.g. saved PRIMASK) passed back to exit.
    std::uint32_t (*enter)(void* ctx) noexcept = nullptr;
    void (*exit)(void* ctx, std::uint32_t state) noexcept = nullptr;
    void* ctx = nullptr;
};

// Saturating increment: a loss counter never wraps back to small values.
inline void saturating_increment(std::atomic<std::uint32_t>& c, std::uint32_t by = 1) noexcept
{
    std::uint32_t cur = c.load(std::memory_order_relaxed);
    for (;;)
    {
        const std::uint32_t next = (cur > 0xFFFFFFFFU - by) ? 0xFFFFFFFFU : cur + by;
        if (next == cur || c.compare_exchange_weak(cur, next, std::memory_order_relaxed,
                                                   std::memory_order_relaxed))
        {
            return;
        }
    }
}

} // namespace clio
