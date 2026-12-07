// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// ARMv7-M / ARMv8-M Mainline DWT cycle counter (DWT_CYCCNT) as a profiling clock.
//
// Only compiled for those architectures (CLIO_PROFILE_HAS_DWT = 1); elsewhere the header is
// empty and CLIO_PROFILE_HAS_DWT = 0.
//
// Notes:
// - Not present on ARMv6-M (Cortex-M0 / M0+ / M1): those cores have no DWT cycle counter.
// - An implementation may omit CYCCNT; DWT_CTRL.NOCYCCNT (bit 25) = 1 then, and enable()
//   returns status::unsupported.
// - Some Cortex-M7 parts implement the CoreSight software lock for the DWT: DWT_LSR.SLI (bit 0)
//   = 1 and DWT_LSR.SLK (bit 1) = 1 mean writes are ignored until 0xC5ACCE55 is written to
//   DWT_LAR. enable() unlocks when the lock is implemented and set.
// - DEMCR.TRCENA (bit 24) must be 1 for the DWT to operate. A debugger may also clear or reuse
//   these registers.
// - CYCCNT is 32 bits (wraps after 2^32 core cycles) and stops while the core clock is gated
//   (WFI/WFE in many low-power modes): do not use it for idle-time accounting across sleep.
// - Register accesses are privileged on most systems (unprivileged access faults when the MPU
//   or the PPB rules forbid it); call enable() from privileged code.
// This adapter has been compiled for Cortex-M targets but not validated on hardware.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/types.hpp"

#include <cstdint>

#if defined(__ARM_ARCH_7M__) || defined(__ARM_ARCH_7EM__) || defined(__ARM_ARCH_8M_MAIN__) ||      \
    defined(__ARM_ARCH_8_1M_MAIN__)
#define CLIO_PROFILE_HAS_DWT 1

namespace clio::profile::dwt
{

inline constexpr std::uintptr_t k_demcr = 0xE000EDFCU; // Debug Exception and Monitor Control
inline constexpr std::uint32_t k_demcr_trcena = 1U << 24U;
inline constexpr std::uintptr_t k_ctrl = 0xE0001000U; // DWT_CTRL
inline constexpr std::uint32_t k_ctrl_cyccntena = 1U << 0U;
inline constexpr std::uint32_t k_ctrl_nocyccnt = 1U << 25U;
inline constexpr std::uintptr_t k_cyccnt = 0xE0001004U; // DWT_CYCCNT
inline constexpr std::uintptr_t k_lar = 0xE0001FB0U;    // DWT_LAR (lock access)
inline constexpr std::uintptr_t k_lsr = 0xE0001FB4U;    // DWT_LSR (lock status)
inline constexpr std::uint32_t k_lsr_sli = 1U << 0U;
inline constexpr std::uint32_t k_lsr_slk = 1U << 1U;
inline constexpr std::uint32_t k_lar_key = 0xC5ACCE55U;

inline volatile std::uint32_t& reg(std::uintptr_t addr) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(addr);
}

// Enables the cycle counter and resets it to 0. Privileged code only.
inline status enable() noexcept
{
    reg(k_demcr) = reg(k_demcr) | k_demcr_trcena;
    const std::uint32_t lsr = reg(k_lsr);
    if ((lsr & k_lsr_sli) != 0U && (lsr & k_lsr_slk) != 0U)
    {
        reg(k_lar) = k_lar_key;
    }
    if ((reg(k_ctrl) & k_ctrl_nocyccnt) != 0U)
    {
        return status::unsupported;
    }
    reg(k_cyccnt) = 0U;
    reg(k_ctrl) = reg(k_ctrl) | k_ctrl_cyccntena;
    return (reg(k_ctrl) & k_ctrl_cyccntena) != 0U ? status::ok : status::unsupported;
}

inline std::uint64_t read(void*) noexcept
{
    return reg(k_cyccnt);
}

// Clock source over CYCCNT. cpu_hz is the core clock frequency (0 = unknown).
inline clock_source clock(std::uint64_t cpu_hz, std::uint8_t domain_id = 0) noexcept
{
    clock_source c;
    c.read = &read;
    c.domain.id = domain_id;
    c.domain.kind = clock_kind::raw_counter;
    c.domain.sync = sync_state::unsynchronised;
    c.domain.counter_bits = 32;
    c.domain.frequency_hz = cpu_hz;
    c.domain.uncertainty_ns = 0xFFFFFFFFU;
    return c;
}

} // namespace clio::profile::dwt

#else
#define CLIO_PROFILE_HAS_DWT 0
#endif
