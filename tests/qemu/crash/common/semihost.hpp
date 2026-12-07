// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// ARM semihosting exit used to end emulator runs (QEMU -semihosting).

#pragma once

#include <cstdint>

[[noreturn]] inline void semihost_exit(std::uint32_t code)
{
    // SYS_EXIT_EXTENDED (0x20) with ADP_Stopped_ApplicationExit.
    static std::uint32_t block[2];
    block[0] = 0x20026U;
    block[1] = code;
    register std::uint32_t r0 __asm("r0") = 0x20;
    register std::uint32_t* r1 __asm("r1") = block;
#if defined(__thumb__) && !defined(__ARM_ARCH_7A__)
    __asm volatile("bkpt 0xAB" : : "r"(r0), "r"(r1) : "memory");
#else
    __asm volatile("svc 0x123456" : : "r"(r0), "r"(r1) : "memory");
#endif
    for (;;)
    {
    }
}
