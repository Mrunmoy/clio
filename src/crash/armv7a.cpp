// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/armv7a.hpp"

#include "clio/crash/decode.hpp"

namespace clio::crash
{

void decode_armv7a(armv7a_entry& e, const armv7a_fault_regs& regs, fault_report& out) noexcept
{
    const auto kind = static_cast<fault_kind>(e.kind);
    const bool thumb = (e.spsr & (1U << 5U)) != 0;
    std::uint32_t adjust = 4;
    if (kind == fault_kind::data_abort)
    {
        adjust = 8;
    }
    else if (kind == fault_kind::undefined_instruction && thumb)
    {
        adjust = 2;
    }
    const std::uint32_t pc = e.lr_exc - adjust;
    e.resume_pc = pc;

    out.arch = arch_id::armv7a;
    out.kind = kind;
    out.pc = pc;
    const std::uint32_t mode = e.spsr & 0x1FU;
    const bool banked = e.banked_valid != 0;
    std::uint8_t flags = flag::frame_valid;
    out.add_register(reg_a::pc, pc);
    if (banked)
    {
        out.add_register(reg_a::lr, e.lr_mode);
        out.add_register(reg_a::sp, e.sp_mode);
        out.sp_valid = true;
        out.sp = e.sp_mode;
        out.snapshot_start = e.sp_mode;
    }
    else
    {
        flags |= flag::registers_partial;
    }
    for (std::uint8_t i = 0; i < 13; ++i)
    {
        out.add_register(i, e.r[i]);
    }
    out.add_register(reg_a::cpsr, e.spsr);
    if (banked && mode != 0x10U && mode != 0x1FU)
    {
        out.add_register(reg_a::spsr, e.spsr_mode);
    }

    out.add_status(fsr_a::dfsr, regs.dfsr);
    out.add_status(fsr_a::ifsr, regs.ifsr);
    out.add_status(fsr_a::dfar, regs.dfar);
    out.add_status(fsr_a::ifar, regs.ifar);
    if (kind == fault_kind::data_abort && armv7a_far_valid(armv7a_fault_status(regs.dfsr), true))
    {
        out.add_address(regs.dfar, address_source::dfar);
    }
    else if (kind == fault_kind::prefetch_abort &&
             armv7a_far_valid(armv7a_fault_status(regs.ifsr), false))
    {
        out.add_address(regs.ifar, address_source::ifar);
    }
    out.flags = flags;
}

} // namespace clio::crash
