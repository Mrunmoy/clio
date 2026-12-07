// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Minimal FreeRTOS task.h mock shim for host compilation and RTOS concurrency qualification tests.

#pragma once

#include "FreeRTOS.h"

inline TaskHandle_t xTaskGetCurrentTaskHandle() noexcept
{
    return clio_mock_freertos::tls_current_task;
}

inline TickType_t xTaskGetTickCount() noexcept
{
    return clio_mock_freertos::global_state().ticks.load(std::memory_order_relaxed);
}

inline TickType_t xTaskGetTickCountFromISR() noexcept
{
    return clio_mock_freertos::global_state().ticks.load(std::memory_order_relaxed);
}

inline void taskENTER_CRITICAL() noexcept
{
    auto& st = clio_mock_freertos::global_state();
    st.lock.lock();
    st.critical_entries.fetch_add(1U, std::memory_order_relaxed);
}

inline void taskEXIT_CRITICAL() noexcept
{
    auto& st = clio_mock_freertos::global_state();
    st.critical_exits.fetch_add(1U, std::memory_order_relaxed);
    st.lock.unlock();
}

inline UBaseType_t taskENTER_CRITICAL_FROM_ISR() noexcept
{
    auto& st = clio_mock_freertos::global_state();
    st.lock.lock();
    st.isr_critical_entries.fetch_add(1U, std::memory_order_relaxed);
    return clio_mock_freertos::tls_isr_mask;
}

inline void taskEXIT_CRITICAL_FROM_ISR(UBaseType_t saved_mask) noexcept
{
    (void)saved_mask;
    auto& st = clio_mock_freertos::global_state();
    st.isr_critical_exits.fetch_add(1U, std::memory_order_relaxed);
    st.lock.unlock();
}
