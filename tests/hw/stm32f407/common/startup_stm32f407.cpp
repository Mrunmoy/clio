// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include <cstddef>
#include <cstdint>

extern "C"
{
    extern std::uint32_t _estack;
    extern std::uint32_t _sstack_limit;
    extern std::uint32_t _sidata;
    extern std::uint32_t _sdata;
    extern std::uint32_t _edata;
    extern std::uint32_t _sbss;
    extern std::uint32_t _ebss;

    using init_fn = void (*)();
    extern init_fn __preinit_array_start[];
    extern init_fn __preinit_array_end[];
    extern init_fn __init_array_start[];
    extern init_fn __init_array_end[];

    int main();

    void Reset_Handler();

    void Default_Handler()
    {
        for (;;)
        {
            __asm__ volatile("wfi");
        }
    }

#define CLIO_WEAK_IRQ(name) void name() __attribute__((weak, alias("Default_Handler")))

    CLIO_WEAK_IRQ(NMI_Handler);
    CLIO_WEAK_IRQ(HardFault_Handler);
    CLIO_WEAK_IRQ(MemManage_Handler);
    CLIO_WEAK_IRQ(BusFault_Handler);
    CLIO_WEAK_IRQ(UsageFault_Handler);
    CLIO_WEAK_IRQ(SVC_Handler);
    CLIO_WEAK_IRQ(DebugMon_Handler);
    CLIO_WEAK_IRQ(PendSV_Handler);
    CLIO_WEAK_IRQ(SysTick_Handler);

    CLIO_WEAK_IRQ(TIM2_IRQHandler);
    CLIO_WEAK_IRQ(TIM3_IRQHandler);
    CLIO_WEAK_IRQ(TIM4_IRQHandler);
    CLIO_WEAK_IRQ(USART1_IRQHandler);
    CLIO_WEAK_IRQ(DMA2_Stream7_IRQHandler);

    using vector_entry = void (*)();

    // Full STM32F407 vector table: 16 core exceptions + 82 peripheral IRQs.
    __attribute__((section(".isr_vector"), used)) const vector_entry g_isr_vector[98] = {
        reinterpret_cast<vector_entry>(&_estack),
        Reset_Handler,
        NMI_Handler,
        HardFault_Handler,
        MemManage_Handler,
        BusFault_Handler,
        UsageFault_Handler,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        SVC_Handler,
        DebugMon_Handler,
        nullptr,
        PendSV_Handler,
        SysTick_Handler,
        // IRQ 0..27
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        // IRQ 28..30: TIM2 (28), TIM3 (29), TIM4 (30)
        TIM2_IRQHandler,
        TIM3_IRQHandler,
        TIM4_IRQHandler,
        // IRQ 31..36
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        // IRQ 37: USART1
        USART1_IRQHandler,
        // IRQ 38..69
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        // IRQ 70: DMA2_Stream7
        DMA2_Stream7_IRQHandler,
        // IRQ 71..81
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
        Default_Handler,
    };

    void Reset_Handler()
    {
        // Enable Cortex-M4F FPU (CP10 and CP11 full access).
        volatile std::uint32_t* const cpacr =
            reinterpret_cast<volatile std::uint32_t*>(0xE000ED88U);
        *cpacr |= (0xFU << 20U);
        __asm__ volatile("dsb\nisb" ::: "memory");

        // Copy .data from Flash to SRAM.
        std::uint32_t* src = &_sidata;
        std::uint32_t* dst = &_sdata;
        while (dst < &_edata)
        {
            *dst++ = *src++;
        }

        // Zero .bss.
        for (std::uint32_t* b = &_sbss; b < &_ebss; ++b)
        {
            *b = 0U;
        }

        // Paint unused main stack with 0xA5A5A5A5 for exact high-water measurement.
        std::uint32_t sp_val = 0U;
        __asm__ volatile("mov %0, sp" : "=r"(sp_val));
        std::uint32_t* paint_end = reinterpret_cast<std::uint32_t*>(sp_val & ~3U) - 8U;
        for (std::uint32_t* p = &_sstack_limit; p < paint_end; ++p)
        {
            *p = 0xA5A5A5A5U;
        }

        for (init_fn* fn = __preinit_array_start; fn < __preinit_array_end; ++fn)
        {
            (*fn)();
        }
        for (init_fn* fn = __init_array_start; fn < __init_array_end; ++fn)
        {
            (*fn)();
        }

        __asm__ volatile("bl main");
        for (;;)
        {
            __asm__ volatile("wfi");
        }
    }

    void __cxa_pure_virtual()
    {
        Default_Handler();
    }

    // Trap any accidental dynamic allocation at runtime (zero-allocation invariant).
    void* _sbrk(std::ptrdiff_t)
    {
        Default_Handler();
        return reinterpret_cast<void*>(-1);
    }

    void _exit(int)
    {
        Default_Handler();
        for (;;)
        {
        }
    }

    int _kill(int, int)
    {
        return -1;
    }

    int _getpid()
    {
        return 1;
    }

    int _close(int)
    {
        return -1;
    }

    int _fstat(int, void*)
    {
        return 0;
    }

    int _isatty(int)
    {
        return 1;
    }

    int _lseek(int, int, int)
    {
        return 0;
    }

    int _read(int, char*, int)
    {
        return 0;
    }

    int _write(int, const char*, int len)
    {
        return len;
    }

} // extern "C"
