// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Fault decoding tables for on-target text output. Constant data only; every function is safe in
// fault context. Host tools carry their own independent decoder.
//
// Sources: ARMv7-M ARM (DDI 0403E) B3.2.15-B3.2.18 (CFSR, HFSR, MMFAR, BFAR); Cortex-M7 TRM
// (DDI 0489) 4.3.13 ABFSR; ARMv7-A ARM (DDI 0406C) B4.1.52 DFSR / B4.1.96 IFSR, short-descriptor
// fault status encodings table B3-23.

#pragma once

#include "clio/crash/record.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::crash
{

struct bit_name
{
    std::uint8_t bit;
    const char* name;
    const char* text;
};

struct bit_table
{
    const bit_name* items;
    std::size_t count;
};

namespace cfsr
{
inline constexpr std::uint32_t iaccviol = 1U << 0U, daccviol = 1U << 1U, munstkerr = 1U << 3U,
                               mstkerr = 1U << 4U, mlsperr = 1U << 5U, mmarvalid = 1U << 7U,
                               ibuserr = 1U << 8U, preciserr = 1U << 9U, impreciserr = 1U << 10U,
                               unstkerr = 1U << 11U, stkerr = 1U << 12U, lsperr = 1U << 13U,
                               bfarvalid = 1U << 15U, undefinstr = 1U << 16U, invstate = 1U << 17U,
                               invpc = 1U << 18U, nocp = 1U << 19U, unaligned = 1U << 24U,
                               divbyzero = 1U << 25U;
}
namespace hfsr
{
inline constexpr std::uint32_t vecttbl = 1U << 1U, forced = 1U << 30U, debugevt = 1U << 31U;
}

// CFSR bits valid for `a`: MLSPERR and LSPERR exist only on ARMv7E-M with an FPU.
[[nodiscard]] bit_table cfsr_bits(arch_id a) noexcept;
[[nodiscard]] bit_table hfsr_bits() noexcept;
[[nodiscard]] bit_table abfsr_bits() noexcept;
// Cortex-M7 ABFSR.AXIMTYPE (bits [9:8], valid when ABFSR.AXIM bit 3 is set; DDI 0489 4.3.13).
[[nodiscard]] const char* abfsr_aximtype_text(std::uint32_t abfsr) noexcept;

// ARMv7-A short-descriptor fault status FS[4:0] = {FSR[10], FSR[3:0]}.
[[nodiscard]] constexpr std::uint8_t armv7a_fault_status(std::uint32_t fsr) noexcept
{
    return static_cast<std::uint8_t>((fsr & 0xFU) | ((fsr >> 6U) & 0x10U));
}
// Text for a DFSR (data = true) or IFSR status; nullptr for reserved encodings.
[[nodiscard]] const char* armv7a_fault_status_text(std::uint8_t fs, bool data) noexcept;
// True when DFAR/IFAR holds the faulting address for status `fs` (false for asynchronous aborts
// and debug events, where the address register is UNKNOWN).
[[nodiscard]] bool armv7a_far_valid(std::uint8_t fs, bool data) noexcept;

[[nodiscard]] const char* fault_kind_name(fault_kind k) noexcept;
[[nodiscard]] const char* arch_name(arch_id a) noexcept;
[[nodiscard]] const char* address_source_name(address_source s) noexcept;
// Register label as printed in the text dump; nullptr when the id is not defined for `a`.
[[nodiscard]] const char* register_name(arch_id a, std::uint8_t id) noexcept;
[[nodiscard]] const char* status_name(arch_id a, std::uint8_t id) noexcept;
[[nodiscard]] const char* signal_name(std::uint32_t signo) noexcept;

} // namespace clio::crash
