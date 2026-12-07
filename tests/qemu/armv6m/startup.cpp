// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Minimal Cortex-M0 startup for the ARMv6-M QEMU test.

#include <cstdint>
#include <cstring>

extern "C"
{
    extern std::uint32_t __data_load, __data_start, __data_end, __bss_start, __bss_end, __stack_top;
    [[noreturn]] void app_main();
    void systick_handler();
    void __libc_init_array();

    [[noreturn]] void reset_handler()
    {
        std::memcpy(&__data_start, &__data_load,
                    static_cast<std::size_t>(&__data_end - &__data_start) * 4U);
        std::memset(&__bss_start, 0, static_cast<std::size_t>(&__bss_end - &__bss_start) * 4U);
        __libc_init_array();
        app_main();
    }

    [[noreturn]] void default_handler()
    {
        for (;;)
        {
        }
    }

    void _init() {}
    void _fini() {}
    void* __dso_handle = nullptr;

    using vector = void (*)();
    [[gnu::used, gnu::section(".vectors")]] const vector g_vectors[16] = {
        reinterpret_cast<vector>(&__stack_top),
        reset_handler,
        default_handler, // NMI
        default_handler, // HardFault
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        default_handler, // SVC
        nullptr,
        nullptr,
        default_handler, // PendSV
        systick_handler,
    };
}
