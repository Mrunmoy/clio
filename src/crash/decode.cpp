// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/decode.hpp"

namespace clio::crash
{

namespace
{
// Order follows Elysium's decode_cfsr (MemManage, BusFault, UsageFault) so dumps read the same.
constexpr bit_name k_cfsr_v7em[] = {
    {0, "IACCVIOL", "Instruction access violation"},
    {1, "DACCVIOL", "Data access violation"},
    {3, "MUNSTKERR", "Unstacking error (MemManage)"},
    {4, "MSTKERR", "Stacking error (MemManage)"},
    {5, "MLSPERR", "Lazy FP stacking error (MemManage)"},
    {7, "MMARVALID", "MMFAR holds the fault address"},
    {8, "IBUSERR", "Instruction bus error"},
    {9, "PRECISERR", "Precise data bus error"},
    {10, "IMPRECISERR", "Imprecise data bus error"},
    {11, "UNSTKERR", "Unstacking error (BusFault)"},
    {12, "STKERR", "Stacking error (BusFault)"},
    {13, "LSPERR", "Lazy FP stacking error (BusFault)"},
    {15, "BFARVALID", "BFAR holds the fault address"},
    {16, "UNDEFINSTR", "Undefined instruction"},
    {17, "INVSTATE", "Invalid EPSR.T bit (ARM state on Thumb-only CPU)"},
    {18, "INVPC", "Invalid EXC_RETURN or PC load"},
    {19, "NOCP", "Coprocessor access"},
    {24, "UNALIGNED", "Unaligned memory access"},
    {25, "DIVBYZERO", "Divide by zero"},
};
// ARMv7-M without the FP extension: bits 5 and 13 are reserved.
constexpr bit_name k_cfsr_v7m[] = {
    k_cfsr_v7em[0],  k_cfsr_v7em[1],  k_cfsr_v7em[2],  k_cfsr_v7em[3],  k_cfsr_v7em[5],
    k_cfsr_v7em[6],  k_cfsr_v7em[7],  k_cfsr_v7em[8],  k_cfsr_v7em[9],  k_cfsr_v7em[10],
    k_cfsr_v7em[12], k_cfsr_v7em[13], k_cfsr_v7em[14], k_cfsr_v7em[15], k_cfsr_v7em[16],
    k_cfsr_v7em[17], k_cfsr_v7em[18],
};
constexpr bit_name k_hfsr[] = {
    {1, "VECTTBL", "Vector table read error"},
    {30, "FORCED", "Escalated to HardFault"},
    {31, "DEBUGEVT", "Debug event"},
};
constexpr bit_name k_abfsr[] = {
    {0, "ITCM", "Asynchronous fault on ITCM"}, {1, "DTCM", "Asynchronous fault on DTCM"},
    {2, "AHBP", "Asynchronous fault on AHBP"}, {3, "AXIM", "Asynchronous fault on AXIM"},
    {4, "EPPB", "Asynchronous fault on EPPB"},
};

template <std::size_t N>
constexpr bit_table table(const bit_name (&t)[N]) noexcept
{
    return {t, N};
}

constexpr const char* k_m_regs[] = {
    "R0",   "R1",  "R2",  "R3",         "R4",      "R5",      "R6",      "R7",
    "R8",   "R9",  "R10", "R11",        "R12",     "SP",      "LR",      "PC",
    "xPSR", "MSP", "PSP", "EXC_RETURN", "CONTROL", "PRIMASK", "BASEPRI", "FAULTMASK"};
constexpr const char* k_a_regs[] = {"R0", "R1",  "R2",  "R3",  "R4", "R5", "R6", "R7",   "R8",
                                    "R9", "R10", "R11", "R12", "SP", "LR", "PC", "CPSR", "SPSR"};
constexpr const char* k_a64_extra[] = {"SP", "PC", "PSTATE", "ESR_EL1", "FAR_EL1"};
constexpr const char* k_x64_regs[] = {"RAX", "RDX", "RCX", "RBX", "RSI", "RDI", "RBP", "RSP", "R8",
                                      "R9",  "R10", "R11", "R12", "R13", "R14", "R15", "RIP"};
constexpr const char* k_a64_x[] = {"X0",  "X1",  "X2",  "X3",  "X4",  "X5",  "X6",  "X7",
                                   "X8",  "X9",  "X10", "X11", "X12", "X13", "X14", "X15",
                                   "X16", "X17", "X18", "X19", "X20", "X21", "X22", "X23",
                                   "X24", "X25", "X26", "X27", "X28", "X29", "X30"};
} // namespace

bit_table cfsr_bits(arch_id a) noexcept
{
    return a == arch_id::armv7em ? table(k_cfsr_v7em) : table(k_cfsr_v7m);
}

bit_table hfsr_bits() noexcept
{
    return table(k_hfsr);
}

bit_table abfsr_bits() noexcept
{
    return table(k_abfsr);
}

const char* abfsr_aximtype_text(std::uint32_t abfsr) noexcept
{
    switch ((abfsr >> 8U) & 0x3U)
    {
        case 0: return "OKAY";
        case 1: return "EXOKAY";
        case 2: return "SLVERR";
        case 3: return "DECERR";
        default: return nullptr;
    }
}

const char* armv7a_fault_status_text(std::uint8_t fs, bool data) noexcept
{
    switch (fs)
    {
        case 0x01: return "Alignment fault";
        case 0x02: return "Debug event";
        case 0x03: return "Access flag fault (section)";
        case 0x04: return data ? "Instruction cache maintenance fault" : nullptr;
        case 0x05: return "Translation fault (section)";
        case 0x06: return "Access flag fault (page)";
        case 0x07: return "Translation fault (page)";
        case 0x08: return "Synchronous external abort";
        case 0x09: return "Domain fault (section)";
        case 0x0B: return "Domain fault (page)";
        case 0x0C: return "Synchronous external abort on translation table walk (L1)";
        case 0x0D: return "Permission fault (section)";
        case 0x0E: return "Synchronous external abort on translation table walk (L2)";
        case 0x0F: return "Permission fault (page)";
        case 0x14: return "Lockdown abort (IMPLEMENTATION DEFINED)";
        case 0x16: return data ? "Asynchronous external abort" : nullptr;
        case 0x18: return data ? "Asynchronous parity error" : nullptr;
        case 0x19: return "Synchronous parity error";
        case 0x1A: return "Coprocessor abort (IMPLEMENTATION DEFINED)";
        case 0x1C: return "Synchronous parity error on translation table walk (L1)";
        case 0x1E: return "Synchronous parity error on translation table walk (L2)";
        default: return nullptr;
    }
}

bool armv7a_far_valid(std::uint8_t fs, bool data) noexcept
{
    if (armv7a_fault_status_text(fs, data) == nullptr)
    {
        return false;
    }
    return fs != 0x02 && fs != 0x16 && fs != 0x18 && fs != 0x14 && fs != 0x1A;
}

const char* fault_kind_name(fault_kind k) noexcept
{
    switch (k)
    {
        case fault_kind::hardfault: return "HardFault";
        case fault_kind::memmanage: return "MemManage";
        case fault_kind::busfault: return "BusFault";
        case fault_kind::usagefault: return "UsageFault";
        case fault_kind::data_abort: return "DataAbort";
        case fault_kind::prefetch_abort: return "PrefetchAbort";
        case fault_kind::undefined_instruction: return "UndefinedInstruction";
        case fault_kind::nmi: return "NMI";
        case fault_kind::posix_signal: return "Signal";
        case fault_kind::assertion: return "Assertion";
        case fault_kind::watchdog: return "Watchdog";
        case fault_kind::software_request: return "SoftwareRequest";
        case fault_kind::secure_fault: return "SecureFault";
        case fault_kind::aarch64_exception: return "AArch64Exception";
        default: return "Unknown";
    }
}

const char* arch_name(arch_id a) noexcept
{
    switch (a)
    {
        case arch_id::armv6m: return "armv6-m";
        case arch_id::armv7m: return "armv7-m";
        case arch_id::armv7em: return "armv7e-m";
        case arch_id::armv7a: return "armv7-a";
        case arch_id::aarch64: return "aarch64";
        case arch_id::x86_64: return "x86_64";
        case arch_id::host: return "host";
        default: return "unknown";
    }
}

const char* address_source_name(address_source s) noexcept
{
    switch (s)
    {
        case address_source::mmfar: return "MMFAR";
        case address_source::bfar: return "BFAR";
        case address_source::dfar: return "DFAR";
        case address_source::ifar: return "IFAR";
        case address_source::far_el1: return "FAR_EL1";
        case address_source::signal_addr: return "si_addr";
        default: return "?";
    }
}

const char* register_name(arch_id a, std::uint8_t id) noexcept
{
    switch (a)
    {
        case arch_id::armv6m:
        case arch_id::armv7m:
        case arch_id::armv7em:
            if (a == arch_id::armv6m && (id == reg_m::basepri || id == reg_m::faultmask))
            {
                return nullptr;
            }
            return id < sizeof k_m_regs / sizeof k_m_regs[0] ? k_m_regs[id] : nullptr;
        case arch_id::armv7a:
            return id < sizeof k_a_regs / sizeof k_a_regs[0] ? k_a_regs[id] : nullptr;
        case arch_id::aarch64:
            if (id <= 30)
            {
                return k_a64_x[id];
            }
            return id <= reg_a64::far_el1 ? k_a64_extra[id - reg_a64::sp] : nullptr;
        case arch_id::x86_64:
            if (id == reg_x64::rflags)
            {
                return "RFLAGS";
            }
            return id < sizeof k_x64_regs / sizeof k_x64_regs[0] ? k_x64_regs[id] : nullptr;
        default: return nullptr;
    }
}

const char* status_name(arch_id a, std::uint8_t id) noexcept
{
    switch (a)
    {
        case arch_id::armv6m:
        case arch_id::armv7m:
        case arch_id::armv7em:
        {
            constexpr const char* n[] = {nullptr, "CFSR",  "HFSR",  "MMFAR", "BFAR",
                                         "AFSR",  "SHCSR", "ABFSR", "SFSR",  "SFAR"};
            return id < 10 ? n[id] : nullptr;
        }
        case arch_id::armv7a:
        {
            constexpr const char* n[] = {nullptr, "DFSR", "IFSR", "DFAR", "IFAR"};
            return id < 5 ? n[id] : nullptr;
        }
        case arch_id::aarch64:
        case arch_id::x86_64:
        case arch_id::host:
        {
            constexpr const char* n[] = {nullptr, "SIGNO", "CODE", "ERRNO", "TRAPNO", "ERR"};
            return id < 6 ? n[id] : nullptr;
        }
        default: return nullptr;
    }
}

const char* signal_name(std::uint32_t signo) noexcept
{
    // Linux numbering (asm-generic and x86); other systems print the number only.
    switch (signo)
    {
        case 4: return "SIGILL";
        case 5: return "SIGTRAP";
        case 6: return "SIGABRT";
        case 7: return "SIGBUS";
        case 8: return "SIGFPE";
        case 11: return "SIGSEGV";
        case 31: return "SIGSYS";
        default: return nullptr;
    }
}

} // namespace clio::crash
