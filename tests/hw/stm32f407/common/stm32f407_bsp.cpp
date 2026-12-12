// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "stm32f407_bsp.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

extern "C"
{
    extern std::uint32_t _estack;
    extern std::uint32_t _sstack_limit;
}

namespace clio::hw::f407
{
namespace
{

inline volatile std::uint32_t& reg32(std::uintptr_t addr) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(addr);
}

inline volatile std::uint8_t& reg8(std::uintptr_t addr) noexcept
{
    return *reinterpret_cast<volatile std::uint8_t*>(addr);
}

// Peripheral base addresses (STM32F407 RM0090).
constexpr std::uintptr_t k_rcc_base = 0x40023800U;
constexpr std::uintptr_t k_flash_base = 0x40023C00U;
constexpr std::uintptr_t k_pwr_base = 0x40007000U;
constexpr std::uintptr_t k_gpioa_base = 0x40020000U;
constexpr std::uintptr_t k_gpioc_base = 0x40020800U;
constexpr std::uintptr_t k_usart1_base = 0x40011000U;
constexpr std::uintptr_t k_dma2_base = 0x40026400U;
constexpr std::uintptr_t k_tim2_base = 0x40000000U;
constexpr std::uintptr_t k_tim3_base = 0x40000400U;

// Cortex-M4 core registers.
constexpr std::uintptr_t k_scb_aircr = 0xE000ED0CU;
constexpr std::uintptr_t k_demcr = 0xE000EDFCU;
constexpr std::uintptr_t k_dwt_ctrl = 0xE0001000U;
constexpr std::uintptr_t k_dwt_cyccnt = 0xE0001004U;
constexpr std::uintptr_t k_nvic_iser0 = 0xE000E100U;
constexpr std::uintptr_t k_nvic_icer0 = 0xE000E180U;
constexpr std::uintptr_t k_nvic_icpr0 = 0xE000E280U;
constexpr std::uintptr_t k_nvic_ipr0 = 0xE000E400U;

// IRQ numbers.
constexpr std::uint32_t k_irq_tim2 = 28U;
constexpr std::uint32_t k_irq_tim3 = 29U;
constexpr std::uint32_t k_irq_dma2_s7 = 70U;

void nvic_set_priority(std::uint32_t irq, std::uint8_t prio4) noexcept
{
    reg8(k_nvic_ipr0 + irq) = static_cast<std::uint8_t>((prio4 & 0x0FU) << 4U);
}

void nvic_enable_irq(std::uint32_t irq) noexcept
{
    reg32(k_nvic_iser0 + (irq / 32U) * 4U) = (1U << (irq % 32U));
}

void nvic_disable_irq(std::uint32_t irq) noexcept
{
    reg32(k_nvic_icer0 + (irq / 32U) * 4U) = (1U << (irq % 32U));
    reg32(k_nvic_icpr0 + (irq / 32U) * 4U) = (1U << (irq % 32U));
}

// DMA2 Stream 7 state.
std::atomic<bool> g_dma_busy{false};
dma_tc_cb_t g_dma_tc_cb = nullptr;
void* g_dma_tc_ctx = nullptr;

// Timer callbacks.
timer_cb_t g_tim2_cb = nullptr;
timer_cb_t g_tim3_cb = nullptr;

} // namespace

void clock_init_168mhz() noexcept
{
    // Set NVIC priority grouping to PRIGROUP=3 (4 bits preemption, 0 subpriority).
    reg32(k_scb_aircr) = (0x5FAU << 16U) | (3U << 8U);

    // Enable PWR clock and select Voltage Scale 1 (required for 168 MHz).
    reg32(k_rcc_base + 0x40U) |= (1U << 28U); // RCC_APB1ENR.PWREN
    reg32(k_pwr_base + 0x00U) |= (1U << 14U); // PWR_CR.VOS = 1

    // Enable HSE (8 MHz external crystal) and wait for HSERDY.
    reg32(k_rcc_base + 0x00U) |= (1U << 16U); // RCC_CR.HSEON
    while ((reg32(k_rcc_base + 0x00U) & (1U << 17U)) == 0U)
    {
    }

    // Configure PLL: PLLM=8, PLLN=336, PLLP=2 (00b), PLLQ=7, PLLSRC=HSE (1).
    // VCO = 8 MHz / 8 * 336 = 336 MHz; SYSCLK = 336 / 2 = 168 MHz; USB = 336 / 7 = 48 MHz.
    reg32(k_rcc_base + 0x04U) = (8U << 0U) | (336U << 6U) | (0U << 16U) | (1U << 22U) | (7U << 24U);

    // Enable PLL and wait for PLLRDY.
    reg32(k_rcc_base + 0x00U) |= (1U << 24U); // RCC_CR.PLLON
    while ((reg32(k_rcc_base + 0x00U) & (1U << 25U)) == 0U)
    {
    }

    // Flash: 5 wait states + prefetch + instruction cache + data cache.
    reg32(k_flash_base + 0x00U) = 5U | (1U << 8U) | (1U << 9U) | (1U << 10U);

    // Prescalers: HPRE=1 (168 MHz), PPRE1=/4 (42 MHz), PPRE2=/2 (84 MHz).
    std::uint32_t cfgr = reg32(k_rcc_base + 0x08U);
    cfgr &= ~((0xFU << 4U) | (0x7U << 10U) | (0x7U << 13U) | 0x3U);
    cfgr |= (0x5U << 10U) | (0x4U << 13U); // APB1=/4, APB2=/2
    reg32(k_rcc_base + 0x08U) = cfgr;

    // Switch SYSCLK to PLL (SW=10b) and wait for SWS=10b.
    reg32(k_rcc_base + 0x08U) = cfgr | 0x2U;
    while (((reg32(k_rcc_base + 0x08U) >> 2U) & 0x3U) != 0x2U)
    {
    }
}

void dwt_init() noexcept
{
    reg32(k_demcr) |= (1U << 24U); // TRCENA
    reg32(k_dwt_cyccnt) = 0U;
    reg32(k_dwt_ctrl) |= 1U; // CYCCNTENA
}

void delay_us(std::uint32_t us) noexcept
{
    const std::uint32_t start = dwt_cycles();
    const std::uint32_t ticks = us * (k_sysclk_hz / 1000000U);
    while ((dwt_cycles() - start) < ticks)
    {
    }
}

void delay_ms(std::uint32_t ms) noexcept
{
    for (std::uint32_t i = 0U; i < ms; ++i)
    {
        delay_us(1000U);
    }
}

void led_init() noexcept
{
    reg32(k_rcc_base + 0x30U) |= (1U << 2U); // RCC_AHB1ENR.GPIOCEN
    // PC13 output mode (01b).
    reg32(k_gpioc_base + 0x00U) = (reg32(k_gpioc_base + 0x00U) & ~(3U << 26U)) | (1U << 26U);
    led_set(false);
}

void led_set(bool on) noexcept
{
    // Active-low on FK407 PC13.
    reg32(k_gpioc_base + 0x18U) = on ? (1U << (13U + 16U)) : (1U << 13U);
}

void led_toggle() noexcept
{
    reg32(k_gpioc_base + 0x14U) ^= (1U << 13U);
}

void usart1_init(std::uint32_t baud) noexcept
{
    reg32(k_rcc_base + 0x30U) |= (1U << 0U); // RCC_AHB1ENR.GPIOAEN
    reg32(k_rcc_base + 0x44U) |= (1U << 4U); // RCC_APB2ENR.USART1EN

    // PA9 (TX), PA10 (RX) -> Alternate Function (10b), High speed (10b), Pull-up on RX, AF7.
    std::uint32_t moder = reg32(k_gpioa_base + 0x00U);
    moder &= ~((3U << 18U) | (3U << 20U));
    moder |= ((2U << 18U) | (2U << 20U));
    reg32(k_gpioa_base + 0x00U) = moder;

    std::uint32_t ospeedr = reg32(k_gpioa_base + 0x08U);
    ospeedr &= ~((3U << 18U) | (3U << 20U));
    ospeedr |= ((2U << 18U) | (2U << 20U));
    reg32(k_gpioa_base + 0x08U) = ospeedr;

    std::uint32_t pupdr = reg32(k_gpioa_base + 0x0CU);
    pupdr &= ~((3U << 18U) | (3U << 20U));
    pupdr |= (1U << 20U); // PA10 pull-up
    reg32(k_gpioa_base + 0x0CU) = pupdr;

    std::uint32_t afrh = reg32(k_gpioa_base + 0x24U);
    afrh &= ~((0xFU << 4U) | (0xFU << 8U));
    afrh |= ((7U << 4U) | (7U << 8U)); // AF7 for PA9 & PA10
    reg32(k_gpioa_base + 0x24U) = afrh;

    // Disable USART1 while configuring.
    reg32(k_usart1_base + 0x0CU) = 0U;
    reg32(k_usart1_base + 0x08U) = (k_apb2_hz + (baud / 2U)) / baud;      // BRR (OVER8=0)
    reg32(k_usart1_base + 0x10U) = 0U;                                    // CR2
    reg32(k_usart1_base + 0x14U) = 0U;                                    // CR3
    reg32(k_usart1_base + 0x0CU) = (1U << 13U) | (1U << 3U) | (1U << 2U); // UE | TE | RE
}

void usart1_write_poll(const std::uint8_t* data, std::size_t len) noexcept
{
    usart1_dma_wait_idle();
    for (std::size_t i = 0U; i < len; ++i)
    {
        while ((reg32(k_usart1_base + 0x00U) & (1U << 7U)) == 0U) // TXE
        {
        }
        reg32(k_usart1_base + 0x04U) = data[i];
    }
    while ((reg32(k_usart1_base + 0x00U) & (1U << 6U)) == 0U) // TC
    {
    }
}

void usart1_puts(const char* s) noexcept
{
    if (s == nullptr)
    {
        return;
    }
    usart1_write_poll(reinterpret_cast<const std::uint8_t*>(s), std::strlen(s));
}

void usart1_printf(const char* fmt, ...) noexcept
{
    char buf[512];
    std::size_t pos = 0U;
    auto push_ch = [&](char c) noexcept
    {
        if (pos + 1U < sizeof(buf))
        {
            buf[pos++] = c;
        }
    };
    auto push_uint = [&](std::uint64_t v, unsigned base) noexcept
    {
        char tmp[24];
        std::size_t n = 0U;
        if (v == 0U)
        {
            tmp[n++] = '0';
        }
        else
        {
            while (v > 0U && n < sizeof(tmp))
            {
                const unsigned d = static_cast<unsigned>(v % base);
                tmp[n++] = static_cast<char>((d < 10U) ? ('0' + d) : ('a' + (d - 10U)));
                v /= base;
            }
        }
        while (n > 0U)
        {
            push_ch(tmp[--n]);
        }
    };

    va_list args;
    va_start(args, fmt);
    for (const char* p = fmt; p != nullptr && *p != '\0'; ++p)
    {
        if (*p != '%')
        {
            push_ch(*p);
            continue;
        }
        ++p;
        int longs = 0;
        while (*p == 'l')
        {
            ++longs;
            ++p;
        }
        if (*p == '\0')
        {
            break;
        }
        switch (*p)
        {
            case '%': push_ch('%'); break;
            case 'c': push_ch(static_cast<char>(va_arg(args, int))); break;
            case 's':
            {
                const char* s = va_arg(args, const char*);
                if (s == nullptr)
                {
                    s = "(null)";
                }
                while (*s != '\0')
                {
                    push_ch(*s++);
                }
                break;
            }
            case 'd':
            case 'i':
            {
                std::int64_t v = 0;
                if (longs >= 2)
                    v = va_arg(args, long long);
                else if (longs == 1)
                    v = va_arg(args, long);
                else
                    v = va_arg(args, int);
                if (v < 0)
                {
                    push_ch('-');
                    push_uint(static_cast<std::uint64_t>(-(v + 1)) + 1U, 10U);
                }
                else
                {
                    push_uint(static_cast<std::uint64_t>(v), 10U);
                }
                break;
            }
            case 'u':
            case 'x':
            {
                const unsigned base = (*p == 'x') ? 16U : 10U;
                std::uint64_t v = 0U;
                if (longs >= 2)
                    v = va_arg(args, unsigned long long);
                else if (longs == 1)
                    v = va_arg(args, unsigned long);
                else
                    v = va_arg(args, unsigned int);
                push_uint(v, base);
                break;
            }
            default:
                push_ch('%');
                push_ch(*p);
                break;
        }
    }
    va_end(args);

    if (pos > 0U)
    {
        usart1_write_poll(reinterpret_cast<const std::uint8_t*>(buf), pos);
    }
}

void usart1_dma_init(std::uint8_t nvic_prio) noexcept
{
    reg32(k_rcc_base + 0x30U) |= (1U << 22U);   // RCC_AHB1ENR.DMA2EN
    reg32(k_usart1_base + 0x14U) |= (1U << 7U); // USART_CR3.DMAT

    // Disable Stream 7 before setup.
    constexpr std::uintptr_t k_s7_cr = k_dma2_base + 0xB8U;
    reg32(k_s7_cr) &= ~1U;
    while ((reg32(k_s7_cr) & 1U) != 0U)
    {
    }

    // Clear all Stream 7 interrupt flags in HIFCR (bits 22..27).
    reg32(k_dma2_base + 0x0CU) = (0x3DU << 22U);
    g_dma_busy.store(false, std::memory_order_release);

    nvic_set_priority(k_irq_dma2_s7, nvic_prio);
    nvic_enable_irq(k_irq_dma2_s7);
}

void usart1_dma_set_tc_callback(dma_tc_cb_t cb, void* ctx) noexcept
{
    g_dma_tc_cb = cb;
    g_dma_tc_ctx = ctx;
}

bool usart1_dma_start(const std::uint8_t* data, std::uint16_t len) noexcept
{
    if (data == nullptr || len == 0U)
    {
        return false;
    }
    bool expected = false;
    if (!g_dma_busy.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return false;
    }

    constexpr std::uintptr_t k_s7_cr = k_dma2_base + 0xB8U;
    constexpr std::uintptr_t k_s7_ndtr = k_dma2_base + 0xBCU;
    constexpr std::uintptr_t k_s7_par = k_dma2_base + 0xC0U;
    constexpr std::uintptr_t k_s7_m0ar = k_dma2_base + 0xC4U;

    // Clear Stream 7 flags and USART1 TC flag.
    reg32(k_dma2_base + 0x0CU) = (0x3DU << 22U);
    reg32(k_usart1_base + 0x00U) &= ~(1U << 6U);

    reg32(k_s7_par) = static_cast<std::uint32_t>(k_usart1_base + 0x04U); // USART1->DR
    reg32(k_s7_m0ar) = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(data));
    reg32(k_s7_ndtr) = len;

    // Channel 4 (USART1_TX), MINC=1, DIR=Mem->Periph (01b), TCIE=1, EN=1.
    __asm__ volatile("dsb" ::: "memory");
    reg32(k_s7_cr) = (4U << 25U) | (1U << 10U) | (1U << 6U) | (1U << 4U) | 1U;
    return true;
}

bool usart1_dma_busy() noexcept
{
    return g_dma_busy.load(std::memory_order_acquire);
}

void usart1_dma_wait_idle() noexcept
{
    while (g_dma_busy.load(std::memory_order_acquire))
    {
    }
    while ((reg32(k_usart1_base + 0x00U) & (1U << 6U)) == 0U) // USART TC
    {
    }
}

void tim2_start(std::uint32_t hz, std::uint8_t nvic_prio, timer_cb_t cb) noexcept
{
    g_tim2_cb = cb;
    reg32(k_rcc_base + 0x40U) |= (1U << 0U);                      // RCC_APB1ENR.TIM2EN
    reg32(k_tim2_base + 0x00U) = 0U;                              // CR1 = 0
    reg32(k_tim2_base + 0x28U) = (k_apb1_tim_hz / 1000000U) - 1U; // 1 MHz tick
    const std::uint32_t arr = (hz > 0U && hz <= 1000000U) ? ((1000000U / hz) - 1U) : 999U;
    reg32(k_tim2_base + 0x2CU) = arr;
    reg32(k_tim2_base + 0x24U) = 0U; // CNT = 0
    reg32(k_tim2_base + 0x14U) = 1U; // EGR.UG
    reg32(k_tim2_base + 0x10U) = 0U; // SR = 0
    reg32(k_tim2_base + 0x0CU) = 1U; // DIER.UIE

    nvic_set_priority(k_irq_tim2, nvic_prio);
    nvic_enable_irq(k_irq_tim2);
    reg32(k_tim2_base + 0x00U) = 1U; // CR1.CEN
}

void tim2_stop() noexcept
{
    reg32(k_tim2_base + 0x00U) = 0U;
    reg32(k_tim2_base + 0x0CU) = 0U;
    nvic_disable_irq(k_irq_tim2);
    reg32(k_tim2_base + 0x10U) = 0U;
    g_tim2_cb = nullptr;
}

void tim3_start(std::uint32_t hz, std::uint8_t nvic_prio, timer_cb_t cb) noexcept
{
    g_tim3_cb = cb;
    reg32(k_rcc_base + 0x40U) |= (1U << 1U); // RCC_APB1ENR.TIM3EN
    reg32(k_tim3_base + 0x00U) = 0U;
    reg32(k_tim3_base + 0x28U) = (k_apb1_tim_hz / 1000000U) - 1U; // 1 MHz tick
    const std::uint32_t arr = (hz > 0U && hz <= 1000000U) ? ((1000000U / hz) - 1U) : 999U;
    reg32(k_tim3_base + 0x2CU) = arr;
    reg32(k_tim3_base + 0x24U) = 0U;
    reg32(k_tim3_base + 0x14U) = 1U;
    reg32(k_tim3_base + 0x10U) = 0U;
    reg32(k_tim3_base + 0x0CU) = 1U;

    nvic_set_priority(k_irq_tim3, nvic_prio);
    nvic_enable_irq(k_irq_tim3);
    reg32(k_tim3_base + 0x00U) = 1U;
}

void tim3_stop() noexcept
{
    reg32(k_tim3_base + 0x00U) = 0U;
    reg32(k_tim3_base + 0x0CU) = 0U;
    nvic_disable_irq(k_irq_tim3);
    reg32(k_tim3_base + 0x10U) = 0U;
    g_tim3_cb = nullptr;
}

std::uint32_t stack_high_water_bytes() noexcept
{
    const std::uint32_t* p = &_sstack_limit;
    const std::uint32_t* const end = &_estack;
    while (p < end && *p == 0xA5A5A5A5U)
    {
        ++p;
    }
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(end) -
                                      reinterpret_cast<std::uintptr_t>(p));
}

std::uint32_t stack_total_bytes() noexcept
{
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&_estack) -
                                      reinterpret_cast<std::uintptr_t>(&_sstack_limit));
}

} // namespace clio::hw::f407

extern "C"
{

    void TIM2_IRQHandler()
    {
        volatile std::uint32_t& sr = *reinterpret_cast<volatile std::uint32_t*>(0x40000010U);
        if ((sr & 1U) != 0U)
        {
            sr = 0U;
            if (clio::hw::f407::g_tim2_cb != nullptr)
            {
                clio::hw::f407::g_tim2_cb();
            }
        }
    }

    void TIM3_IRQHandler()
    {
        volatile std::uint32_t& sr = *reinterpret_cast<volatile std::uint32_t*>(0x40000410U);
        if ((sr & 1U) != 0U)
        {
            sr = 0U;
            if (clio::hw::f407::g_tim3_cb != nullptr)
            {
                clio::hw::f407::g_tim3_cb();
            }
        }
    }

    void DMA2_Stream7_IRQHandler()
    {
        volatile std::uint32_t& hisr = *reinterpret_cast<volatile std::uint32_t*>(0x40026404U);
        volatile std::uint32_t& hifcr = *reinterpret_cast<volatile std::uint32_t*>(0x4002640CU);
        if ((hisr & (1U << 27U)) != 0U) // TCIF7
        {
            hifcr = (0x3DU << 22U);
            clio::hw::f407::g_dma_busy.store(false, std::memory_order_release);
            if (clio::hw::f407::g_dma_tc_cb != nullptr)
            {
                clio::hw::f407::g_dma_tc_cb(clio::hw::f407::g_dma_tc_ctx);
            }
        }
        else
        {
            hifcr = (0x3DU << 22U);
        }
    }

} // extern "C"
