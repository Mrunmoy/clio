// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#pragma once

#include <cstddef>
#include <cstdint>

namespace clio::hw::f407
{

inline constexpr std::uint32_t k_sysclk_hz = 168000000U;
inline constexpr std::uint32_t k_apb1_hz = 42000000U;
inline constexpr std::uint32_t k_apb1_tim_hz = 84000000U;
inline constexpr std::uint32_t k_apb2_hz = 84000000U;

/// Configure 8 MHz HSE -> 168 MHz SYSCLK, Flash 5WS + caches, NVIC PRIGROUP=3 (4-bit preemption).
void clock_init_168mhz() noexcept;

/// Enable DWT cycle counter at 168 MHz.
void dwt_init() noexcept;

/// Read current 32-bit DWT->CYCCNT cycle counter.
[[nodiscard]] inline std::uint32_t dwt_cycles() noexcept
{
    return *reinterpret_cast<const volatile std::uint32_t*>(0xE0001004U);
}

/// Convert cycles at 168 MHz to nanoseconds (64-bit safe).
[[nodiscard]] inline std::uint64_t cycles_to_ns(std::uint64_t cycles) noexcept
{
    return (cycles * 1000000000ULL) / k_sysclk_hz;
}

/// Busy-wait using DWT->CYCCNT.
void delay_us(std::uint32_t us) noexcept;
void delay_ms(std::uint32_t ms) noexcept;

/// Configure PC13 user LED (active-low).
void led_init() noexcept;
void led_set(bool on) noexcept;
void led_toggle() noexcept;

/// Configure USART1 on PA9 (TX) / PA10 (RX), AF7, 8N1.
void usart1_init(std::uint32_t baud) noexcept;

/// Blocking polling write to USART1 (always waits for TC at end).
void usart1_write_poll(const std::uint8_t* data, std::size_t len) noexcept;
void usart1_puts(const char* s) noexcept;
void usart1_printf(const char* fmt, ...) noexcept __attribute__((format(printf, 1, 2)));

/// Configure DMA2 Stream 7 Channel 4 for non-blocking USART1 TX.
void usart1_dma_init(std::uint8_t nvic_prio = 8U) noexcept;

using dma_tc_cb_t = void (*)(void* ctx) noexcept;
void usart1_dma_set_tc_callback(dma_tc_cb_t cb, void* ctx) noexcept;

/// Start a non-blocking DMA2 Stream 7 transfer to USART1->DR.
/// Returns false if a DMA transfer is already in progress.
[[nodiscard]] bool usart1_dma_start(const std::uint8_t* data, std::uint16_t len) noexcept;
[[nodiscard]] bool usart1_dma_busy() noexcept;
void usart1_dma_wait_idle() noexcept;

/// Hardware timers TIM2 and TIM3 (APB1 84 MHz -> 1 MHz tick) for real/nested ISR testing.
using timer_cb_t = void (*)() noexcept;
void tim2_start(std::uint32_t hz, std::uint8_t nvic_prio, timer_cb_t cb) noexcept;
void tim2_stop() noexcept;
void tim3_start(std::uint32_t hz, std::uint8_t nvic_prio, timer_cb_t cb) noexcept;
void tim3_stop() noexcept;

/// Scan the 0xA5A5A5A5 stack paint region and return peak main-stack bytes used.
[[nodiscard]] std::uint32_t stack_high_water_bytes() noexcept;

/// Return total main-stack size configured by the linker script.
[[nodiscard]] std::uint32_t stack_total_bytes() noexcept;

/// Return true if currently executing inside an ARM exception/ISR (IPSR != 0).
[[nodiscard]] inline bool in_isr() noexcept
{
    std::uint32_t ipsr = 0U;
    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    return (ipsr & 0x1FFU) != 0U;
}

} // namespace clio::hw::f407
