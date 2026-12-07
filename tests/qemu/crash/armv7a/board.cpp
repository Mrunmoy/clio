// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// QEMU vexpress-a9: PL011 UART0 and fault triggers (undefined, data abort, prefetch abort).

#include "board.hpp"

#include <cstdint>

extern "C"
{
    void clio_qemu_a9_undef();
    void clio_qemu_a9_unaligned(std::uintptr_t address);
    void clio_qemu_a9_bkpt();
}

namespace
{
constexpr std::uintptr_t k_uart = 0x10009000U;
volatile std::uint32_t& uart(std::uintptr_t off)
{
    return *reinterpret_cast<volatile std::uint32_t*>(k_uart + off);
}
} // namespace

void board_init()
{
    uart(0x30) = 0x301U; // CR: UARTEN | TXE | RXE
}

void board_putc(char c)
{
    while ((uart(0x18) & (1U << 5U)) != 0U) // FR.TXFF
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

void board_enable_faults() {}

void board_trigger(int fault)
{
    switch (fault)
    {
        case 1: clio_qemu_a9_undef(); break;
        case 2: clio_qemu_a9_unaligned(0x60000102U); break;
        case 3: clio_qemu_a9_bkpt(); break;
        default: break;
    }
}
