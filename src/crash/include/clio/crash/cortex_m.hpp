// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Cortex-M capture adapter (ARMv6-M, ARMv7-M, ARMv7E-M).
//
// Portable part (this header, cortex_m.cpp): decode_cortex_m() turns the register block written by
// the assembly entry stub plus the SCB fault registers into a fault_report. It runs on the host in
// unit tests with synthetic frames.
//
// Target part (arch/cortex_m_target.cpp + arch/armv7m_entry.S or arch/armv6m_entry.S): point the
// HardFault (and on ARMv7-M MemManage, BusFault, UsageFault) vectors at
// clio_crash_cortex_m_handler. The stub saves r4-r11, EXC_RETURN, MSP, PSP, CONTROL, PRIMASK,
// BASEPRI, FAULTMASK and IPSR, then calls clio_crash_cortex_m_fault(), which reads the SCB, decodes
// and calls handle_fault(). If on_crash returns true the stub returns from the exception; otherwise
// the core halts in a WFI loop. Optional symbols clio_crash_emergency_stack_bottom/_top (weak) give
// the handler a separate stack when MSP lies outside that range.

#pragma once

#include "clio/crash/capture.hpp"
#include "clio/crash/memory.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::crash
{

// Written by the entry stub. Layout is shared with assembly; do not reorder.
struct cortex_m_entry
{
    std::uint32_t r4_r11[8];  // 0
    std::uint32_t exc_return; // 32
    std::uint32_t msp;        // 36: MSP at exception entry (frame address when MSP was used)
    std::uint32_t psp;        // 40
    std::uint32_t control;    // 44
    std::uint32_t primask;    // 48
    std::uint32_t basepri;    // 52 (0 on ARMv6-M)
    std::uint32_t faultmask;  // 56 (0 on ARMv6-M)
    std::uint32_t ipsr;       // 60: active exception number
};
static_assert(sizeof(cortex_m_entry) == 64);

struct cortex_m_fault_regs
{
    std::uint32_t cfsr = 0;
    std::uint32_t hfsr = 0;
    std::uint32_t mmfar = 0;
    std::uint32_t bfar = 0;
    std::uint32_t afsr = 0;
    std::uint32_t shcsr = 0;
    std::uint32_t abfsr = 0;
    bool has_abfsr = false; // Cortex-M7 only
};

inline constexpr std::uint32_t k_basic_frame = 0x20;
inline constexpr std::uint32_t k_extended_frame = 0x68;

// Fills `out` (arch, kind, flags, registers, status, fault addresses, sp, snapshot start, pc).
// `regs` is nullptr on ARMv6-M, which has no fault status registers. The stacked frame is read
// only through `regions`; a frame outside them, or one flagged by a stacking error, is not used.
void decode_cortex_m(arch_id arch, const cortex_m_entry& e, const cortex_m_fault_regs* regs,
                     const region_list& regions, fault_report& out) noexcept;

// ---- target only (compiled for Cortex-M) -------------------------------------------------------

// Enables the MemManage, BusFault and UsageFault handlers (SHCSR) and, optionally, the
// divide-by-zero and unaligned-access traps (CCR). ARMv7-M only.
void cortex_m_enable_fault_handlers(bool div0_trap, bool unaligned_trap) noexcept;

} // namespace clio::crash

extern "C"
{
    void clio_crash_cortex_m_handler();
    // Returns nonzero to resume the faulting context.
    int clio_crash_cortex_m_fault(clio::crash::cortex_m_entry* e) noexcept;
}
