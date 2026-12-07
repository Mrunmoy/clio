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
    const bool resume = handle_fault(r);
    if (resume)
    {
        // DDI 0406C B3.13.3: clear DFSR (c5/c0/0) and IFSR (c5/c0/1) before resuming.
        const std::uint32_t zero = 0;
        __asm volatile("mcr p15, 0, %0, c5, c0, 0" ::"r"(zero) : "memory");
        __asm volatile("mcr p15, 0, %0, c5, c0, 1" ::"r"(zero) : "memory");
        __asm volatile("isb" ::: "memory");
    }
    return resume ? 1 : 0;
}
