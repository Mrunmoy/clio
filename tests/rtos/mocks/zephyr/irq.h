// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Minimal Zephyr irq.h mock shim for host compilation and RTOS tests.

#pragma once

#include "zephyr/kernel.h"

inline unsigned int irq_lock() noexcept
{
    auto& st = clio_mock_zephyr::global_state();
    st.lock.lock();
    st.irq_locks.fetch_add(1U, std::memory_order_relaxed);
    return clio_mock_zephyr::tls_irq_key;
}

inline void irq_unlock(unsigned int key) noexcept
{
    (void)key;
    auto& st = clio_mock_zephyr::global_state();
    st.irq_unlocks.fetch_add(1U, std::memory_order_relaxed);
    st.lock.unlock();
}
