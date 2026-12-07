// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// QEMU mps2-an386 board support: CMSDK UART0/UART1, SysTick time base, stack painting, malloc
// accounting through --wrap, semihosting exit.

#include "board.hpp"

#include <clio_generated_config.h>
#include <cstddef>
#include <cstdint>

extern "C"
{
    extern std::uint32_t __stack_top[], __stack_bottom[];
    extern std::uint32_t __data_load[], __data_start[], __data_end[], __bss_start[], __bss_end[];
    extern void (*__init_array_start[])();
    extern void (*__init_array_end[])();
    int main();
    void reset_handler();
    void* __real_malloc(std::size_t n);
    void* __real__malloc_r(void* r, std::size_t n);
    void* __real_calloc(std::size_t n, std::size_t m);
    void* __real_realloc(void* p, std::size_t n);
}

namespace
{
constexpr std::uint32_t k_paint = 0xC1105A5AU;
constexpr std::uint32_t k_sysclk = 25000000U; // mps2-an386 SYSCLK in QEMU
volatile std::uint32_t g_ms = 0;
volatile std::uint32_t g_mallocs = 0;

volatile std::uint32_t& reg(std::uintptr_t a)
{
    return *reinterpret_cast<volatile std::uint32_t*>(a);
}
void uart_putc(std::uintptr_t base, std::uint8_t c)
{
    while ((reg(base + 4) & 1U) != 0)
    {
    }
    reg(base) = c;
}
void systick_handler()
{
    g_ms = g_ms + 1;
}
void fault_handler()
{
    console_puts("ACCEPT unexpected fault\n");
    board_exit(10);
}
} // namespace

extern "C" void reset_handler()
{
    // Paint the stack below the current frame so the high-water mark can be measured.
    std::uint32_t* sp = nullptr;
    __asm volatile("mov %0, sp" : "=r"(sp));
    for (std::uint32_t* p = __stack_bottom; p < sp - 16; ++p)
    {
        *p = k_paint;
    }
    for (std::uint32_t *s = __data_load, *d = __data_start; d < __data_end;)
    {
        *d++ = *s++;
    }
    for (std::uint32_t* b = __bss_start; b < __bss_end;)
    {
        *b++ = 0;
    }
#if defined(__ARM_FP)
    reg(0xE000ED88U) = reg(0xE000ED88U) | (0xFU << 20U);
    __asm volatile("dsb\n\tisb");
#endif
    for (auto* f = __init_array_start; f < __init_array_end; ++f)
    {
        (*f)();
    }
    board_exit(main());
}

using vector = void (*)();
__attribute__((section(".vectors"), used))
const vector g_vectors[16] = {reinterpret_cast<vector>(__stack_top),
                              reset_handler,
                              fault_handler,
                              fault_handler,
                              fault_handler,
                              fault_handler,
                              fault_handler,
                              nullptr,
                              nullptr,
                              nullptr,
                              nullptr,
                              fault_handler,
                              fault_handler,
                              nullptr,
                              fault_handler,
                              systick_handler};

void board_init()
{
    reg(0x40004008U) = 1;                     // UART0 TX enable
    reg(0x40005008U) = 1;                     // UART1 TX enable
    reg(0xE000E014U) = k_sysclk / 1000U - 1U; // SysTick reload: 1 ms
    reg(0xE000E018U) = 0;
    reg(0xE000E010U) = 7; // processor clock, interrupt, enable
}

void uart0_write(const std::uint8_t* data, std::size_t n)
{
    for (std::size_t i = 0; i < n; ++i)
    {
        uart_putc(0x40004000U, data[i]);
    }
}

void console_write(const char* s, std::size_t n)
{
    for (std::size_t i = 0; i < n; ++i)
    {
        uart_putc(0x40005000U, static_cast<std::uint8_t>(s[i]));
    }
}

void console_puts(const char* s)
{
    std::size_t n = 0;
    while (s[n] != '\0')
    {
        ++n;
    }
    console_write(s, n);
}

void console_u32(const char* label, std::uint32_t v)
{
    char buf[11];
    int i = 10;
    buf[i] = '\0';
    do
    {
        buf[--i] = static_cast<char>('0' + v % 10U);
        v /= 10U;
    } while (v != 0U);
    console_puts(label);
    console_puts(&buf[i]);
    console_puts("\n");
}

std::uint64_t board_ticks()
{
    // Microseconds: millisecond count plus the elapsed part of the current SysTick period.
    std::uint32_t ms = 0;
    std::uint32_t val = 0;
    do
    {
        ms = g_ms;
        val = reg(0xE000E018U);
    } while (ms != g_ms);
    const std::uint32_t reload = reg(0xE000E014U) + 1U;
    return static_cast<std::uint64_t>(ms) * 1000U + ((reload - val) * 1000U) / reload;
}

std::uint32_t board_stack_high_water()
{
    const std::uint32_t* p = __stack_bottom;
    while (p < __stack_top && *p == k_paint)
    {
        ++p;
    }
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(__stack_top) -
                                      reinterpret_cast<std::uintptr_t>(p));
}

std::uint32_t board_malloc_calls()
{
    return g_mallocs;
}

void board_exit(int code)
{
    static std::uint32_t block[2];
    block[0] = 0x20026U;
    block[1] = static_cast<std::uint32_t>(code);
    register std::uint32_t r0 __asm("r0") = 0x20;
    register std::uint32_t* r1 __asm("r1") = block;
    __asm volatile("bkpt 0xAB" : : "r"(r0), "r"(r1) : "memory");
    for (;;)
    {
    }
}

extern "C" void _init() {}
extern "C" void _fini() {}

// Heap accounting. newlib's stdio may allocate stream buffers; the counts are reported.
extern "C" void* __wrap_malloc(std::size_t n)
{
    g_mallocs = g_mallocs + 1;
    return __real_malloc(n);
}
extern "C" void* __wrap__malloc_r(void* r, std::size_t n)
{
    g_mallocs = g_mallocs + 1;
    return __real__malloc_r(r, n);
}
extern "C" void* __wrap_calloc(std::size_t n, std::size_t m)
{
    g_mallocs = g_mallocs + 1;
    return __real_calloc(n, m);
}
extern "C" void* __wrap_realloc(void* p, std::size_t n)
{
    g_mallocs = g_mallocs + 1;
    return __real_realloc(p, n);
}

#if !(CLIO_ENABLE && CLIO_ENABLE_STDIO_COMPAT)
// Without Clio's stdio bridge, standard output goes straight to the console.
extern "C" int _write(int, char* buf, int len)
{
    console_write(buf, static_cast<std::size_t>(len));
    return len;
}
#endif
