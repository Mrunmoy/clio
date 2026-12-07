// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Cortex-M target glue: SCB reads and the C entry called by armv7m_entry.S / armv6m_entry.S.

#include "clio/crash/cortex_m.hpp"

namespace
{
using clio::crash::arch_id;

#if defined(__ARM_ARCH_6M__)
constexpr arch_id k_arch = arch_id::armv6m;
#elif defined(__ARM_ARCH_7EM__)
constexpr arch_id k_arch = arch_id::armv7em;
#elif defined(__ARM_ARCH_7M__)
constexpr arch_id k_arch = arch_id::armv7m;
#else
#error "cortex_m_target.cpp requires an ARMv6-M, ARMv7-M or ARMv7E-M target"
#endif

constexpr std::uintptr_t k_cpuid = 0xE000ED00U;
constexpr std::uintptr_t k_ccr = 0xE000ED14U;
constexpr std::uintptr_t k_shcsr = 0xE000ED24U;
constexpr std::uintptr_t k_cfsr = 0xE000ED28U;
constexpr std::uintptr_t k_hfsr = 0xE000ED2CU;
constexpr std::uintptr_t k_mmfar = 0xE000ED34U;
constexpr std::uintptr_t k_bfar = 0xE000ED38U;
constexpr std::uintptr_t k_afsr = 0xE000ED3CU;
constexpr std::uintptr_t k_abfsr = 0xE000EFA8U; // Cortex-M7 only
constexpr std::uint32_t k_part_m7 = 0xC27U;

[[maybe_unused]] volatile std::uint32_t& reg(std::uintptr_t a) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(a);
}
} // namespace

namespace clio::crash
{

void cortex_m_enable_fault_handlers(bool div0_trap, bool unaligned_trap) noexcept
{
#if !defined(__ARM_ARCH_6M__)
    std::uint32_t ccr = reg(k_ccr);
    ccr = div0_trap ? ccr | (1U << 4U) : ccr & ~(1U << 4U);
    ccr = unaligned_trap ? ccr | (1U << 3U) : ccr & ~(1U << 3U);
    reg(k_ccr) = ccr;
    reg(k_shcsr) = reg(k_shcsr) | (1U << 16U) | (1U << 17U) | (1U << 18U);
    __asm volatile("dsb\n\tisb" ::: "memory");
#else
    (void)div0_trap;
    (void)unaligned_trap;
#endif
}

} // namespace clio::crash

extern "C" int clio_crash_cortex_m_fault(clio::crash::cortex_m_entry* e) noexcept
{
    using namespace clio::crash;
    const capture_config* cfg = installed();
    fault_report r;
    if (cfg != nullptr && cfg->context.core_id != nullptr)
    {
        r.core = cfg->context.core_id(cfg->context.ctx);
    }
#if defined(__ARM_ARCH_6M__)
    decode_cortex_m(k_arch, *e, nullptr, cfg != nullptr ? cfg->regions : region_list{}, r);
#else
    cortex_m_fault_regs fr;
    // CFSR first: the valid bits decide whether MMFAR/BFAR are meaningful.
    fr.cfsr = reg(k_cfsr);
    fr.mmfar = reg(k_mmfar);
    fr.bfar = reg(k_bfar);
    fr.hfsr = reg(k_hfsr);
    fr.afsr = reg(k_afsr);
    fr.shcsr = reg(k_shcsr);
#if !defined(CLIO_CRASH_NO_ABFSR)
    fr.has_abfsr = ((reg(k_cpuid) >> 4U) & 0xFFFU) == k_part_m7;
    if (fr.has_abfsr)
    {
        fr.abfsr = reg(k_abfsr);
    }
#endif
    decode_cortex_m(k_arch, *e, &fr, cfg != nullptr ? cfg->regions : region_list{}, r);
#endif
    r.frame = e;
    const bool resume = handle_fault(r);
#if !defined(__ARM_ARCH_6M__)
    if (resume)
    {
        // Sticky SCB fault status bits are W1C; clear the captured bits before resuming so a
        // recovered fault does not look like a live fault on later inspection or faults.
        // Cortex-M7 ABFSR is cleared by writing 0 (DDI 0489 4.3.13).
        reg(k_cfsr) = fr.cfsr;
        reg(k_hfsr) = fr.hfsr;
#if !defined(CLIO_CRASH_NO_ABFSR)
        if (fr.has_abfsr)
        {
            reg(k_abfsr) = 0U;
        }
#endif
        __asm volatile("dsb\n\tisb" ::: "memory");
    }
#endif
    return resume ? 1 : 0;
}
