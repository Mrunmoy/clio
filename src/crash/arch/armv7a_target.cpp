// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// ARMv7-A target glue: CP15 fault registers and the C entry called by armv7a_entry.S.

#include "clio/crash/armv7a.hpp"

extern "C" int clio_crash_armv7a_fault(clio::crash::armv7a_entry* e) noexcept
{
    using namespace clio::crash;
    armv7a_fault_regs fr;
    __asm volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(fr.dfsr));
    __asm volatile("mrc p15, 0, %0, c5, c0, 1" : "=r"(fr.ifsr));
    __asm volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(fr.dfar));
    __asm volatile("mrc p15, 0, %0, c6, c0, 2" : "=r"(fr.ifar));
    const capture_config* cfg = installed();
    fault_report r;
    if (cfg != nullptr && cfg->context.core_id != nullptr)
    {
        r.core = cfg->context.core_id(cfg->context.ctx);
    }
    else
    {
        std::uint32_t mpidr;
        __asm volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(mpidr));
        r.core = static_cast<std::uint8_t>(mpidr & 0x3U);
    }
    decode_armv7a(*e, fr, r);
    r.frame = e;
    return handle_fault(r) ? 1 : 0;
}
