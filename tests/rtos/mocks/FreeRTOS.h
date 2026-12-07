// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Minimal FreeRTOS mock shim for host compilation and RTOS concurrency qualification tests.

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

using BaseType_t = std::int32_t;
using UBaseType_t = std::uint32_t;
using TickType_t = std::uint32_t;
using TaskHandle_t = void*;

inline constexpr BaseType_t pdFALSE = 0;
inline constexpr BaseType_t pdTRUE = 1;
inline constexpr std::uint32_t configTICK_RATE_HZ = 1000U;

namespace clio_mock_freertos
{

struct state
{
    std::atomic<TickType_t> ticks{0};
    std::atomic<std::uint32_t> critical_entries{0};
    std::atomic<std::uint32_t> critical_exits{0};
    std::atomic<std::uint32_t> isr_critical_entries{0};
    std::atomic<std::uint32_t> isr_critical_exits{0};
    std::recursive_mutex lock;
};

inline state& global_state() noexcept
{
    static state s;
    return s;
}

inline thread_local TaskHandle_t tls_current_task = nullptr;
inline thread_local BaseType_t tls_in_isr = pdFALSE;
inline thread_local UBaseType_t tls_isr_mask = 0xA5U;

} // namespace clio_mock_freertos

inline BaseType_t xPortIsInsideInterrupt() noexcept
{
    return clio_mock_freertos::tls_in_isr;
}
