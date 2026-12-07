// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// QEMU mps2-an385 / an386 / an500 board (CMSDK UART0) and, with CLIO_QEMU_NRF51, the microbit
// board (nRF51822, Cortex-M0, nRF UART0): vector table, startup, UART, semihosting exit.
// The application thread runs on PSP (as under an RTOS); handlers use MSP, and the crash handler
// switches to a dedicated emergency stack.

#include "../common/board.hpp"

#include "clio/crash/cortex_m.hpp"

#include <cstdint>

extern "C"
{
    extern std::uint32_t __data_load, __data_start, __data_end, __bss_start, __bss_end;
    extern std::uint32_t __stack_top;
    extern void (*__init_array_start[])();
    extern void (*__init_array_end[])();
    int main();
    [[noreturn]] void reset_handler();
    void default_handler();
}

namespace
{
#if defined(CLIO_QEMU_NRF51)
constexpr std::uintptr_t k_uart0 = 0x40002000U;
constexpr std::uint32_t k_ram_size = 16U * 1024U;
#else
constexpr std::uintptr_t k_uart0 = 0x40004000U;
constexpr std::uint32_t k_ram_size = 256U * 1024U;
#endif
alignas(8) std::uint32_t g_thread_stack[512];

volatile std::uint32_t& reg(std::uintptr_t a) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(a);
}

int semihost(int op, const void* arg) noexcept
{
    register int r0 __asm("r0") = op;
    register const void* r1 __asm("r1") = arg;
    __asm volatile("bkpt 0xab" : "+r"(r0) : "r"(r1) : "memory");
    return r0;
}
} // namespace

[[gnu::section(".vectors"), gnu::used]] void (*const g_vectors[16])() = {
    reinterpret_cast<void (*)()>(&__stack_top),
    reset_handler,
    clio_crash_cortex_m_handler, // NMI
    clio_crash_cortex_m_handler, // HardFault
    clio_crash_cortex_m_handler, // MemManage
    clio_crash_cortex_m_handler, // BusFault
    clio_crash_cortex_m_handler, // UsageFault
    default_handler,
    default_handler,
    default_handler,
    default_handler,
    default_handler, // SVCall
    default_handler,
    default_handler,
    default_handler, // PendSV
    default_handler, // SysTick
};

extern "C" void default_handler()
{
    board_exit(10);
}

extern "C" [[noreturn]] void reset_handler()
{
    std::uint32_t* src = &__data_load;
    for (std::uint32_t* d = &__data_start; d < &__data_end;)
    {
        *d++ = *src++;
    }
    for (std::uint32_t* d = &__bss_start; d < &__bss_end;)
    {
        *d++ = 0;
    }
#if defined(__ARM_FP)
    reg(0xE000ED88U) = reg(0xE000ED88U) | (0xFU << 20U); // CPACR: CP10/CP11 full access
    __asm volatile("dsb\n\tisb");
#endif
    for (auto* f = __init_array_start; f < __init_array_end; ++f)
    {
        (*f)();
    }
    // Thread mode on PSP.
    __asm volatile("msr psp, %0\n\t"
                   "movs r0, #2\n\t"
                   "msr control, r0\n\t"
                   "isb" ::"r"(g_thread_stack + 512)
                   : "r0", "memory");
    board_exit(main());
}

const clio::crash::memory_region k_board_ram{0x20000000U, k_ram_size, nullptr};

#if defined(CLIO_QEMU_NRF51)
void board_init() noexcept
{
    reg(k_uart0 + 0x500) = 4; // ENABLE
    reg(k_uart0 + 0x008) = 1; // TASKS_STARTTX
}

void board_put_char(char c) noexcept
{
    reg(k_uart0 + 0x11C) = 0; // EVENTS_TXDRDY
    reg(k_uart0 + 0x51C) = static_cast<std::uint8_t>(c);
    while (reg(k_uart0 + 0x11C) == 0)
    {
    }
}
#else
void board_init() noexcept
{
    reg(k_uart0 + 0x10) = 16; // BAUDDIV
    reg(k_uart0 + 0x08) = 1;  // CTRL.TXEN
}

void board_put_char(char c) noexcept
{
    while ((reg(k_uart0 + 0x04) & 1U) != 0) // STATE.TXFULL
    {
    }
    reg(k_uart0) = static_cast<std::uint8_t>(c);
}
#endif

void board_exit(int code) noexcept
{
    const std::uint32_t block[2] = {0x20026U, static_cast<std::uint32_t>(code)};
    semihost(0x20, block); // SYS_EXIT_EXTENDED, ADP_Stopped_ApplicationExit
    for (;;)
    {
    }
}

bool board_reset() noexcept
{
    __asm volatile("dsb");
    reg(0xE000ED0CU) = 0x05FA0004U; // AIRCR: VECTKEY | SYSRESETREQ
    __asm volatile("dsb");
    return true;
}

void board_enable_fault_traps() noexcept
{
    clio::crash::cortex_m_enable_fault_handlers(true, false);
}

bool board_skip_faulting_instruction(const clio::crash::crash_event& ev) noexcept
{
    const auto* e = static_cast<const clio::crash::cortex_m_entry*>(ev.report->frame);
    auto* frame = reinterpret_cast<std::uint32_t*>((e->exc_return & 4U) != 0 ? e->psp : e->msp);
    const auto pc = frame[6];
    const auto half = *reinterpret_cast<const std::uint16_t*>(pc);
    // 32-bit Thumb encodings start with 0b11101, 0b11110 or 0b11111.
    frame[6] = pc + ((half >> 11U) >= 0x1DU ? 4U : 2U);
    return true;
}
