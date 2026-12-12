// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#pragma once

// 1 kHz SysTick tick rate matching tx_initialize_low_level.S (168 MHz / 1000).
#define TX_TIMER_TICKS_PER_SECOND (1000UL)

// Enable ThreadX stack filling and high-water tracking (tx_thread_stack_highest_ptr).
#define TX_ENABLE_STACK_CHECKING
