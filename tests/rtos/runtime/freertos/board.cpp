// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// QEMU mps2-an385 (ARM Cortex-M3) board support for real FreeRTOS kernel execution.
// Wires FreeRTOS vPortSVCHandler, xPortPendSVHandler, xPortSysTickHandler, plus
// NVIC IRQ0 (software-triggered via NVIC->STIR) for real hardware ISR preemption.

#include "board.hpp"

#include <cstddef>
#include <cstdint>

extern "C"
{
    extern std::uint32_t __stack_top[];
    extern std::uint32_t __data_load[], __data_start[], __data_end[], __bss_start[], __bss_end[];
    extern void (*__init_array_start[])();
    extern void (*__init_array_end[])();
    int main();
    void reset_handler();

    // FreeRTOS ARM_CM3 port handlers.
    void vPortSVCHandler();
    void xPortPendSVHandler();
    void xPortSysTickHandler();

    // Application-provided NVIC IRQ0 handler.
    void app_irq0_handler();

    void board_assert_failed(const char* file, int line)
    {
        console_puts("FREERTOS ASSERT FAILED: ");
        console_puts(file);
        console_u32(" line=", static_cast<std::uint32_t>(line));
        board_exit(20);
    }

    void _init() {}
    void _fini() {}
}

namespace
{

volatile std::uint32_t& reg(std::uintptr_t addr) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(addr);
}

volatile std::uint8_t& reg8(std::uintptr_t addr) noexcept
{
    return *reinterpret_cast<volatile std::uint8_t*>(addr);
}

void uart_putc(std::uint8_t c) noexcept
{
    constexpr std::uintptr_t k_uart0 = 0x40004000U;
    while ((reg(k_uart0 + 4U) & 1U) != 0U)
    {
    }
    reg(k_uart0) = c;
}

void fault_handler()
{
    console_puts("FREERTOS UNEXPECTED FAULT\n");
    board_exit(10);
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
        *b++ = 0U;
    }
    for (auto* f = __init_array_start; f < __init_array_end; ++f)
    {
        (*f)();
    }
    board_exit(main());
}

using vector = void (*)();
__attribute__((section(".vectors"), used))
const vector g_vectors[17] = {
    reinterpret_cast<vector>(__stack_top), // 0: Initial SP
    reset_handler,                         // 1: Reset
    fault_handler,                         // 2: NMI
    fault_handler,                         // 3: HardFault
    fault_handler,                         // 4: MemManage
    fault_handler,                         // 5: BusFault
    fault_handler,                         // 6: UsageFault
    nullptr,                               // 7
    nullptr,                               // 8
    nullptr,                               // 9
    nullptr,                               // 10
    vPortSVCHandler,                       // 11: SVCall (FreeRTOS)
    fault_handler,                         // 12: DebugMonitor
    nullptr,                               // 13
    xPortPendSVHandler,                    // 14: PendSV (FreeRTOS)
    xPortSysTickHandler,                   // 15: SysTick (FreeRTOS)
    app_irq0_handler                       // 16: External IRQ0 (real NVIC ISR)
};

void board_init() noexcept
{
    // Enable CMSDK UART0 TX.
    reg(0x40004008U) = 1U;

    // Configure NVIC IRQ0 priority to 0xA0 (within configMAX_SYSCALL_INTERRUPT_PRIORITY)
    // and enable IRQ0 in NVIC ISER0. Also allow unprivileged/software STIR trigger.
    reg8(0xE000E400U) = 0xA0U;       // NVIC IPR0 = 0xA0
    reg(0xE000E100U) = (1U << 0U);   // NVIC ISER0 |= bit 0
}

void board_trigger_irq0() noexcept
{
    // Software Trigger Interrupt Register (NVIC->STIR) fires real Cortex-M3 IRQ0.
    reg(0xE000EF00U) = 0U;
    __asm volatile("dsb\n\tisb" ::: "memory");
}

void console_puts(const char* s) noexcept
{
    while (*s != '\0')
    {
        uart_putc(static_cast<std::uint8_t>(*s));
        ++s;
    }
}

void console_u32(const char* label, std::uint32_t v) noexcept
{
    char buf[12];
    int i = 11;
    buf[i] = '\0';
    do
    {
        buf[--i] = static_cast<char>('0' + (v % 10U));
        v /= 10U;
    } while (v != 0U);
    console_puts(label);
    console_puts(&buf[i]);
    console_puts("\n");
}

[[noreturn]] void board_exit(int code) noexcept
{
    static std::uint32_t block[2];
    block[0] = 0x20026U; // ADP_Stopped_ApplicationExit
    block[1] = static_cast<std::uint32_t>(code);
    register std::uint32_t r0 __asm("r0") = 0x20U; // SYS_EXIT_EXTENDED
    register std::uint32_t* r1 __asm("r1") = block;
    __asm volatile("bkpt 0xAB" : : "r"(r0), "r"(r1) : "memory");
    for (;;)
    {
    }
}
