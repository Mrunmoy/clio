// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#pragma once

void board_init();
void board_putc(char c);
void board_puts(const char* s);
void board_enable_faults();
void board_trigger(int fault);
