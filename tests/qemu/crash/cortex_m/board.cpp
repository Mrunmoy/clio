// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// QEMU mps2-an385/an386/an500: CMSDK UART0, vector table and fault triggers.

#include "board.hpp"

#include "clio/crash/cortex_m.hpp"

#include <cstdint>

extern "C"
{
    extern std::uint32_t __stack_top[];
    extern std::uint32_t __data_load[], __data_start[], __data_end[], __bss_start[], __bss_end[];
    int main();
    void reset_handler();
    void clio_qemu_udiv_zero();
    void clio_qemu_bad_store();
    void clio_qemu_undef();
}

namespace
{
constexpr std::uintptr_t k_uart = 0x40004000U;
volatile std::uint32_t& uart(std::uintptr_t off)
{
    return *reinterpret_cast<volatile std::uint32_t*>(k_uart + off);
}
void default_handler()
{
    board_puts("QEMU-TEST unexpected exception\r\n");
    for (;;)
    {
    }
}
} // namespace

extern "C" void reset_handler()
{
    for (std::uint32_t *s = __data_load, *d = __data_start; d < __data_end;)
    {
        *d++ = *s++;
    }
    for (std::uint32_t* b = __bss_start; b < __bss_end;)
    {
        *b++ = 0;
    }
#if defined(__ARM_FP)
    // Enable CP10/CP11 so the FPU-related paths (extended frames) are reachable.
    *reinterpret_cast<volatile std::uint32_t*>(0xE000ED88U) |= (0xFU << 20U);
    __asm volatile("dsb\n\tisb");
#endif
    main();
    for (;;)
    {
    }
}

using vector = void (*)();
__attribute__((section(".vectors"), used)) const vector g_vectors[16] = {
    reinterpret_cast<vector>(__stack_top),
    reset_handler,
    clio_crash_cortex_m_handler, // NMI
    clio_crash_cortex_m_handler, // HardFault
    clio_crash_cortex_m_handler, // MemManage
    clio_crash_cortex_m_handler, // BusFault
    clio_crash_cortex_m_handler, // UsageFault
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    default_handler, // SVC
    default_handler,
    nullptr,
    default_handler, // PendSV
    default_handler, // SysTick
};

void board_init()
{
    uart(0x10) = 16; // BAUDDIV (ignored by QEMU, required by hardware)
    uart(0x08) = 1;  // TX enable
}

void board_putc(char c)
{
    while ((uart(0x04) & 1U) != 0)
    {
    }
    uart(0x00) = static_cast<std::uint8_t>(c);
}

void board_puts(const char* s)
{
    while (*s != '\0')
    {
        board_putc(*s++);
    }
}

void board_enable_faults()
{
    clio::crash::cortex_m_enable_fault_handlers(true, false);
}

void board_trigger(int fault)
{
    switch (fault)
    {
        case 1: clio_qemu_udiv_zero(); break;
        case 2: clio_qemu_bad_store(); break;
        default: clio_qemu_undef(); break;
    }
}
