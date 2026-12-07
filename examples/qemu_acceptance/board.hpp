// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#pragma once

#include <cstddef>
#include <cstdint>

void board_init();
void uart0_write(const std::uint8_t* data, std::size_t n); // binary capture channel
void console_write(const char* s, std::size_t n);          // human console (UART1)
void console_puts(const char* s);
void console_u32(const char* label, std::uint32_t v);
std::uint64_t board_ticks(); // 1 MHz-equivalent monotonic microseconds from SysTick
std::uint32_t board_stack_high_water();
std::uint32_t board_malloc_calls();
[[noreturn]] void board_exit(int code);
