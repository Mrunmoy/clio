// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// 32-bit atomics on plain words (retained memory cannot hold std::atomic objects that need
// construction). ARMv6-M has no exclusive monitor: there the read-modify-write runs with PRIMASK
// set, which is atomic on the single-core Cortex-M0/M0+ against every exception except NMI and
// HardFault (and HardFault cannot be preempted by anything that claims a slot except NMI).

#pragma once

#include <atomic>
#include <cstdint>

namespace clio::crash::detail
{

#if defined(__ARM_ARCH_6M__)
inline std::uint32_t irq_save() noexcept
{
    std::uint32_t p;
    __asm volatile("mrs %0, primask\n\tcpsid i" : "=r"(p)::"memory");
    return p;
}
inline void irq_restore(std::uint32_t p) noexcept
{
    __asm volatile("msr primask, %0" ::"r"(p) : "memory");
}
inline bool cas32(std::uint32_t* obj, std::uint32_t expected, std::uint32_t desired) noexcept
{
    const std::uint32_t s = irq_save();
    volatile std::uint32_t* v = obj;
    const bool ok = *v == expected;
    if (ok)
    {
        *v = desired;
    }
    irq_restore(s);
    return ok;
}
inline std::uint32_t fetch_add32(std::uint32_t* obj, std::uint32_t d) noexcept
{
    const std::uint32_t s = irq_save();
    volatile std::uint32_t* v = obj;
    const std::uint32_t old = *v;
    *v = old + d;
    irq_restore(s);
    return old;
}
inline std::uint32_t load32(const std::uint32_t* obj) noexcept
{
    return *static_cast<const volatile std::uint32_t*>(obj);
}
inline void store32(std::uint32_t* obj, std::uint32_t v) noexcept
{
    __asm volatile("" ::: "memory");
    *static_cast<volatile std::uint32_t*>(obj) = v;
}
#else
inline bool cas32(std::uint32_t* obj, std::uint32_t expected, std::uint32_t desired) noexcept
{
    return std::atomic_ref<std::uint32_t>(*obj).compare_exchange_strong(
        expected, desired, std::memory_order_acq_rel, std::memory_order_acquire);
}
inline std::uint32_t fetch_add32(std::uint32_t* obj, std::uint32_t d) noexcept
{
    return std::atomic_ref<std::uint32_t>(*obj).fetch_add(d, std::memory_order_acq_rel);
}
inline std::uint32_t load32(const std::uint32_t* obj) noexcept
{
    return std::atomic_ref<std::uint32_t>(*const_cast<std::uint32_t*>(obj))
        .load(std::memory_order_acquire);
}
inline void store32(std::uint32_t* obj, std::uint32_t v) noexcept
{
    std::atomic_ref<std::uint32_t>(*obj).store(v, std::memory_order_release);
}
#endif

} // namespace clio::crash::detail
