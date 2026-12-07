// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Minimal ThreadX tx_api.h mock shim for host compilation and RTOS tests.

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

using UINT = unsigned int;
using ULONG = std::uint32_t;

struct TX_THREAD
{
    std::uint32_t id = 0;
};

inline constexpr UINT TX_INT_DISABLE = 0x10U;
inline constexpr UINT TX_INT_ENABLE = 0x00U;
inline constexpr std::uint32_t TX_TIMER_TICKS_PER_SECOND = 100U;

namespace clio_mock_threadx
{

struct state
{
    std::atomic<ULONG> time_ticks{0};
    std::atomic<std::uint32_t> int_disables{0};
    std::atomic<std::uint32_t> int_restores{0};
    std::recursive_mutex lock;
};

inline state& global_state() noexcept
{
    static state s;
    return s;
}

inline thread_local TX_THREAD* tls_current_thread = nullptr;
inline thread_local UINT tls_prev_posture = TX_INT_ENABLE;

} // namespace clio_mock_threadx

inline TX_THREAD* tx_thread_identify() noexcept
{
    return clio_mock_threadx::tls_current_thread;
}

inline UINT tx_interrupt_control(UINT new_posture) noexcept
{
    auto& st = clio_mock_threadx::global_state();
    if (new_posture == TX_INT_DISABLE)
    {
        st.lock.lock();
        st.int_disables.fetch_add(1U, std::memory_order_relaxed);
        return clio_mock_threadx::tls_prev_posture;
    }
    st.int_restores.fetch_add(1U, std::memory_order_relaxed);
    st.lock.unlock();
    return TX_INT_DISABLE;
}

inline ULONG tx_time_get() noexcept
{
    return clio_mock_threadx::global_state().time_ticks.load(std::memory_order_relaxed);
}
