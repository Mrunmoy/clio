// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Minimal Zephyr kernel.h mock shim for host compilation and RTOS tests.

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

struct k_thread
{
    std::uint32_t id = 0;
};

using k_tid_t = k_thread*;

inline constexpr std::uint32_t CONFIG_SYS_CLOCK_TICKS_PER_SEC = 10000U;

namespace clio_mock_zephyr
{

struct state
{
    std::atomic<std::int64_t> uptime_ticks{0};
    std::atomic<std::uint32_t> irq_locks{0};
    std::atomic<std::uint32_t> irq_unlocks{0};
    std::recursive_mutex lock;
};

inline state& global_state() noexcept
{
    static state s;
    return s;
}

inline thread_local k_tid_t tls_current_thread = nullptr;
inline thread_local bool tls_in_isr = false;
inline thread_local unsigned int tls_irq_key = 0x5AU;

} // namespace clio_mock_zephyr

inline k_tid_t k_current_get() noexcept
{
    return clio_mock_zephyr::tls_current_thread;
}

inline bool k_is_in_isr() noexcept
{
    return clio_mock_zephyr::tls_in_isr;
}

inline std::int64_t k_uptime_ticks() noexcept
{
    return clio_mock_zephyr::global_state().uptime_ticks.load(std::memory_order_relaxed);
}
