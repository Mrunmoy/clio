// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// ARMv7-A capture adapter (Cortex-A9 class): Data Abort, Prefetch Abort, Undefined Instruction.
//
// Target part (arch/armv7a_entry.S + arch/armv7a_target.cpp): point the abort and undefined
// vectors at clio_crash_armv7a_data_abort / _prefetch_abort / _undefined. Each stub runs on the
// exception mode's own stack (set up by startup; the faulting stack is never written), saves
// r0-r12, LR and SPSR of the exception mode, briefly switches to the interrupted mode with IRQ and
// FIQ masked to read its banked SP, LR and SPSR, then calls clio_crash_armv7a_fault().
// If on_crash returns true the stub restores r0-r12 and returns to entry.resume_pc with
// entry.spsr (default: re-execute the faulting instruction); otherwise it halts in a WFI loop.
//
// Portable part (decode_armv7a) derives the faulting PC from LR and SPSR.T:
//   Data Abort: LR - 8 (ARM and Thumb)   Prefetch Abort: LR - 4
//   Undefined: LR - 4 in ARM state, LR - 2 in Thumb state     (DDI 0406C table B1-7)

#pragma once

#include "clio/crash/capture.hpp"

#include <cstdint>

namespace clio::crash
{

struct armv7a_entry
{
    std::uint32_t r[13];        // 0
    std::uint32_t lr_exc;       // 52: LR of the exception mode
    std::uint32_t spsr;         // 56: CPSR of the interrupted context
    std::uint32_t sp_mode;      // 60: banked SP of the interrupted mode
    std::uint32_t lr_mode;      // 64: banked LR of the interrupted mode
    std::uint32_t spsr_mode;    // 68: SPSR of the interrupted mode (0 for USR/SYS)
    std::uint8_t kind;          // 72: fault_kind
    std::uint8_t banked_valid;  // 73: non-zero if sp_mode/lr_mode/spsr_mode were read
    std::uint16_t reserved;     // 74
    std::uint32_t resume_pc;    // 76: written by decode_armv7a; used on resume
};
static_assert(sizeof(armv7a_entry) == 80);

struct armv7a_fault_regs
{
    std::uint32_t dfsr = 0;
    std::uint32_t ifsr = 0;
    std::uint32_t dfar = 0;
    std::uint32_t ifar = 0;
};

// Fills `out` and sets e.resume_pc to the faulting instruction.
void decode_armv7a(armv7a_entry& e, const armv7a_fault_regs& regs, fault_report& out) noexcept;

} // namespace clio::crash

extern "C"
{
    void clio_crash_armv7a_data_abort();
    void clio_crash_armv7a_prefetch_abort();
    void clio_crash_armv7a_undefined();
    int clio_crash_armv7a_fault(clio::crash::armv7a_entry* e) noexcept;
}
