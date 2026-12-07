// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/cortex_m.hpp"

#include "clio/crash/decode.hpp"

namespace clio::crash
{

namespace
{
fault_kind kind_from_ipsr(std::uint32_t ipsr) noexcept
{
    switch (ipsr & 0x1FFU)
    {
        case 2: return fault_kind::nmi;
        case 3: return fault_kind::hardfault;
        case 4: return fault_kind::memmanage;
        case 5: return fault_kind::busfault;
        case 6: return fault_kind::usagefault;
        case 7: return fault_kind::secure_fault;
        default: return fault_kind::unknown;
    }
}
} // namespace

void decode_cortex_m(arch_id arch, const cortex_m_entry& e, const cortex_m_fault_regs* regs,
                     const region_list& regions, fault_report& out) noexcept
{
    const bool v6 = arch == arch_id::armv6m;
    out.arch = arch;
    out.kind = kind_from_ipsr(e.ipsr);

    // EXC_RETURN[31:24] is 0xFF for every architected value; anything else means the stub was
    // not entered from an exception and the frame location is unknown.
    const bool exc_ok = (e.exc_return >> 24U) == 0xFFU;
    const std::uint32_t frame_sp = (e.exc_return & 0x4U) != 0 ? e.psp : e.msp;
    const bool extended = !v6 && (e.exc_return & 0x10U) == 0;
    const std::uint32_t frame_size = extended ? k_extended_frame : k_basic_frame;
    const bool stacking_error =
        regs != nullptr && (regs->cfsr & (cfsr::mstkerr | cfsr::stkerr)) != 0;

    std::uint8_t flags = extended ? flag::fpu_frame : 0;
    std::uint32_t f[8]{};
    bool frame_valid = exc_ok && !stacking_error && regions.contains(frame_sp, frame_size);
    for (unsigned i = 0; frame_valid && i < 8; ++i)
    {
        frame_valid = regions.read32(std::uint64_t{frame_sp} + 4U * i, f[i]);
    }
    if (stacking_error)
    {
        flags |= flag::stack_overflow_suspected;
    }

    if (frame_valid)
    {
        flags |= flag::frame_valid;
        // Pre-exception SP: frame size plus the 4-byte alignment pad flagged by xPSR[9].
        const std::uint64_t sp =
            std::uint64_t{frame_sp} + frame_size + (((f[7] >> 9U) & 1U) != 0 ? 4U : 0U);
        out.add_register(reg_m::pc, f[6]);
        out.add_register(reg_m::lr, f[5]);
        out.add_register(reg_m::sp, sp);
        for (std::uint8_t i = 0; i < 4; ++i)
        {
            out.add_register(i, f[i]);
        }
        out.add_register(reg_m::r12, f[4]);
        out.add_register(reg_m::xpsr, f[7]);
        out.sp_valid = true;
        out.sp = sp;
        out.pc = f[6];
        out.snapshot_start = frame_sp;
    }
    else
    {
        flags |= flag::registers_partial;
        out.snapshot_start = exc_ok && regions.contains(frame_sp, 4) ? frame_sp : 0;
    }
    for (std::uint8_t i = 0; i < 8; ++i)
    {
        out.add_register(static_cast<std::uint8_t>(reg_m::r4 + i), e.r4_r11[i]);
    }
    out.add_register(reg_m::msp, e.msp);
    out.add_register(reg_m::psp, e.psp);
    out.add_register(reg_m::control, e.control);
    out.add_register(reg_m::primask, e.primask);
    if (!v6)
    {
        out.add_register(reg_m::basepri, e.basepri);
        out.add_register(reg_m::faultmask, e.faultmask);
    }
    out.add_register(reg_m::exc_return, e.exc_return);

    if (regs != nullptr && !v6)
    {
        out.add_status(fsr_m::cfsr, regs->cfsr);
        out.add_status(fsr_m::hfsr, regs->hfsr);
        out.add_status(fsr_m::mmfar, regs->mmfar);
        out.add_status(fsr_m::bfar, regs->bfar);
        out.add_status(fsr_m::afsr, regs->afsr);
        out.add_status(fsr_m::shcsr, regs->shcsr);
        if (regs->has_abfsr)
        {
            out.add_status(fsr_m::abfsr, regs->abfsr);
        }
        // MMFAR/BFAR hold an address only while their valid bit is set (they may share one
        // physical register, and are otherwise stale or UNKNOWN).
        if ((regs->cfsr & cfsr::mmarvalid) != 0)
        {
            out.add_address(regs->mmfar, address_source::mmfar);
        }
        if ((regs->cfsr & cfsr::bfarvalid) != 0)
        {
            out.add_address(regs->bfar, address_source::bfar);
        }
    }
    out.flags = flags;
}

} // namespace clio::crash
