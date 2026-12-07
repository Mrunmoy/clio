// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Board interface for the emulated crash-capture firmware (one implementation per CPU family).

#pragma once

#include "clio/crash/capture.hpp"

#include <cstdint>

enum class test_fault : int
{
    div0 = 1,
    mem = 2,
    undef = 3,
};

void board_init() noexcept;
void board_put_char(char c) noexcept;
[[noreturn]] void board_exit(int code) noexcept;
// Warm reset that keeps RAM (Cortex-M: AIRCR.SYSRESETREQ). Returns false if unsupported.
bool board_reset() noexcept;
void board_enable_fault_traps() noexcept;
// Edits the adapter frame so the faulting instruction is skipped on resume.
bool board_skip_faulting_instruction(const clio::crash::crash_event& ev) noexcept;
extern const clio::crash::memory_region k_board_ram;

extern "C"
{
    // Each trigger saves the pre-fault SP in r4 and the faulting instruction address in r5.
    void trigger_div0();
    void trigger_mem();
    void trigger_undef();
}
