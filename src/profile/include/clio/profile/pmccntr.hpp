// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// ARMv7-A Performance Monitors cycle counter (PMCCNTR) as a profiling clock.
//
// Only compiled for ARMv7-A (CLIO_PROFILE_HAS_PMCCNTR = 1); elsewhere the header is empty.
// Registers are CP15 c9 accesses (ARM ARM ARMv7-A/R, Performance Monitors Extension):
//   PMCR       MRC/MCR p15, 0, Rt, c9, c12, 0   E (bit 0) enable, C (bit 2) reset cycle counter,
//                                              D (bit 3) count every 64th cycle
//   PMCNTENSET MCR     p15, 0, Rt, c9, c12, 1   bit 31 enables PMCCNTR
//   PMOVSR     MCR     p15, 0, Rt, c9, c12, 3   bit 31 cycle counter overflow (write 1 clears)
//   PMCCNTR    MRC     p15, 0, Rt, c9, c13, 0   32-bit cycle count
//   PMUSERENR  MCR     p15, 0, Rt, c9, c14, 0   bit 0 EN: allow PL0 (user mode) access
// enable() and enable_user_access() must run at PL1 or higher; at PL0 they raise an Undefined
// Instruction exception. read() works at PL0 only after PMUSERENR.EN was set by privileged code
// (Linux leaves it clear by default, so user-space reads trap unless a kernel module sets it).
// The Performance Monitors Extension is optional in ARMv7-A; Cortex-A5/A7/A8/A9/A15 implement
// it. This adapter has been compiled for ARMv7-A but not validated on hardware.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/types.hpp"

#include <cstdint>

#if defined(__ARM_ARCH) && (__ARM_ARCH == 7) && defined(__ARM_ARCH_PROFILE) &&                     \
    (__ARM_ARCH_PROFILE == 'A')
#define CLIO_PROFILE_HAS_PMCCNTR 1

namespace clio::profile::pmu
{

inline constexpr std::uint32_t k_pmcr_e = 1U << 0U;
inline constexpr std::uint32_t k_pmcr_c = 1U << 2U;
inline constexpr std::uint32_t k_pmcr_d = 1U << 3U;
inline constexpr std::uint32_t k_cycle_bit = 1U << 31U;

inline std::uint32_t read_pmcr() noexcept
{
    std::uint32_t v = 0;
    __asm__ volatile("mrc p15, 0, %0, c9, c12, 0" : "=r"(v));
    return v;
}

inline void write_pmcr(std::uint32_t v) noexcept
{
    __asm__ volatile("mcr p15, 0, %0, c9, c12, 0" : : "r"(v));
}

// Enables and resets the cycle counter. divide_by_64 sets PMCR.D. PL1 only.
inline status enable(bool divide_by_64 = false) noexcept
{
    std::uint32_t pmcr = read_pmcr();
    pmcr |= k_pmcr_e | k_pmcr_c;
    pmcr = divide_by_64 ? (pmcr | k_pmcr_d) : (pmcr & ~k_pmcr_d);
    write_pmcr(pmcr);
    __asm__ volatile("mcr p15, 0, %0, c9, c12, 3" : : "r"(k_cycle_bit)); // clear overflow
    __asm__ volatile("mcr p15, 0, %0, c9, c12, 1" : : "r"(k_cycle_bit)); // PMCNTENSET.C
    __asm__ volatile("isb" ::: "memory");
    return status::ok;
}

// Allows user-mode (PL0) reads of the counters. PL1 only.
inline void enable_user_access() noexcept
{
    __asm__ volatile("mcr p15, 0, %0, c9, c14, 0" : : "r"(1U));
}

inline std::uint64_t read(void*) noexcept
{
    std::uint32_t v = 0;
    __asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(v));
    return v;
}

// Clock source over PMCCNTR. hz is the counting frequency (cpu_hz, or cpu_hz / 64 with D).
inline clock_source clock(std::uint64_t hz, std::uint8_t domain_id = 0) noexcept
{
    clock_source c;
    c.read = &read;
    c.domain.id = domain_id;
    c.domain.kind = clock_kind::raw_counter;
    c.domain.sync = sync_state::unsynchronised;
    c.domain.counter_bits = 32;
    c.domain.frequency_hz = hz;
    c.domain.uncertainty_ns = 0xFFFFFFFFU;
    return c;
}

} // namespace clio::profile::pmu

#else
#define CLIO_PROFILE_HAS_PMCCNTR 0
#endif
