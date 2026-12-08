// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#pragma once

#include <cstdint>

void board_init() noexcept;
void console_puts(const char* s) noexcept;
void console_u32(const char* label, std::uint32_t v) noexcept;
void board_trigger_irq0() noexcept;
[[noreturn]] void board_exit(int code) noexcept;
