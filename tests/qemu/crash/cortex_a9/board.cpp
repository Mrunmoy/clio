// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// QEMU vexpress-a9 board: PL011 UART0, semihosting exit (SVC 0x123456). No warm-reset test here.

#include "../common/board.hpp"

#include "clio/crash/armv7a.hpp"

#include <cstdint>

extern "C"
{
    extern void (*__init_array_start[])();
    extern void (*__init_array_end[])();
    int main();
    void board_start();
}

namespace
{
constexpr std::uintptr_t k_uart0 = 0x10009000U;

volatile std::uint32_t& reg(std::uintptr_t a) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(a);
}
} // namespace

extern "C" void board_start()
{
    for (auto* f = __init_array_start; f < __init_array_end; ++f)
    {
        (*f)();
    }
    board_exit(main());
}

const clio::crash::memory_region k_board_ram{0x60000000U, 0x01000000U, nullptr};

void board_init() noexcept {}

void board_put_char(char c) noexcept
{
    while ((reg(k_uart0 + 0x18) & (1U << 5U)) != 0) // FR.TXFF
    {
    }
    reg(k_uart0) = static_cast<std::uint8_t>(c);
}

void board_exit(int code) noexcept
{
    const std::uint32_t block[2] = {0x20026U, static_cast<std::uint32_t>(code)};
    register std::uint32_t r0 __asm("r0") = 0x20; // SYS_EXIT_EXTENDED
    register const std::uint32_t* r1 __asm("r1") = block;
    __asm volatile("svc 0x123456" : "+r"(r0) : "r"(r1) : "memory");
    for (;;)
    {
    }
}

bool board_reset() noexcept
{
    return false;
}

// Identity-mapped short-descriptor sections with the 1 MiB section at 0xCCC00000 left unmapped,
// so trigger_mem takes a real translation fault (QEMU treats unmapped physical addresses with the
// MMU off as RAZ/WI on this machine). Caches stay off.
alignas(16384) std::uint32_t g_l1[4096];

void board_enable_fault_traps() noexcept
{
    for (std::uint32_t i = 0; i < 4096; ++i)
    {
        const bool ram = i >= 0x600U && i < 0x800U;
        // RAM: normal memory (TEX=001 C=1 B=1), others: device (B=1); AP=0b11, section.
        g_l1[i] = i == 0xCCCU ? 0U : (i << 20U) | (ram ? 0x1C0EU : 0xC06U);
    }
    __asm volatile("dsb\n\t"
                   "mcr p15, 0, %0, c2, c0, 2\n\t" // TTBCR = 0
                   "mcr p15, 0, %1, c2, c0, 0\n\t" // TTBR0
                   "mcr p15, 0, %2, c3, c0, 0\n\t" // DACR: all domains client
                   "mcr p15, 0, %0, c8, c7, 0\n\t" // TLBIALL
                   "dsb\n\t"
                   "isb\n\t"
                   "mrc p15, 0, r0, c1, c0, 0\n\t"
                   "orr r0, r0, #1\n\t" // SCTLR.M
                   "mcr p15, 0, r0, c1, c0, 0\n\t"
                   "isb" ::"r"(0U),
                   "r"(reinterpret_cast<std::uintptr_t>(g_l1)), "r"(0x55555555U)
                   : "r0", "memory");
}

bool board_skip_faulting_instruction(const clio::crash::crash_event& ev) noexcept
{
    auto* e = static_cast<clio::crash::armv7a_entry*>(ev.report->frame);
    if ((e->spsr & (1U << 5U)) == 0)
    {
        e->resume_pc += 4;
        return true;
    }
    const auto half = *reinterpret_cast<const std::uint16_t*>(e->resume_pc);
    e->resume_pc += (half >> 11U) >= 0x1DU ? 4U : 2U;
    return true;
}
