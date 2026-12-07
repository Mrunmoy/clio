/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
 *
 * Atomic library functions for ARMv6-M (Cortex-M0/M0+/M1), which has no exclusive-access
 * instructions. GCC lowers std::atomic read-modify-write operations on this architecture to
 * calls of __atomic_*_N; this file provides them by masking interrupts (PRIMASK) around the
 * plain operation.
 *
 * Correct only on a single core. A multi-core ARMv6-M system (for example two Cortex-M0+
 * cores sharing SRAM) must provide these functions itself, using a hardware spinlock. Enable
 * with -DCLIO_ARMV6M_ATOMICS=ON (the arm-cortex-m0plus toolchain file does).
 *
 * The functions are defined under private names and bound to the libatomic names with asm
 * labels, so the compiler's built-in declarations of __atomic_* are not redeclared.
 */

#include <stdbool.h>
#include <stdint.h>

static inline uint32_t clio_irq_save(void)
{
    uint32_t primask;
    __asm__ volatile("mrs %0, primask\n\tcpsid i" : "=r"(primask) : : "memory");
    return primask;
}

static inline void clio_irq_restore(uint32_t primask)
{
    __asm__ volatile("msr primask, %0" : : "r"(primask) : "memory");
}

#define CLIO_ATOMIC_BASIC(N, T)                                                                    \
    T clio_atomic_load_##N(const volatile void* p, int m) __asm__("__atomic_load_" #N);           \
    T clio_atomic_load_##N(const volatile void* p, int m)                                          \
    {                                                                                              \
        (void)m;                                                                                   \
        uint32_t s = clio_irq_save();                                                              \
        T v = *(const volatile T*)p;                                                               \
        clio_irq_restore(s);                                                                       \
        return v;                                                                                  \
    }                                                                                              \
    void clio_atomic_store_##N(volatile void* p, T v, int m) __asm__("__atomic_store_" #N);       \
    void clio_atomic_store_##N(volatile void* p, T v, int m)                                       \
    {                                                                                              \
        (void)m;                                                                                   \
        uint32_t s = clio_irq_save();                                                              \
        *(volatile T*)p = v;                                                                       \
        clio_irq_restore(s);                                                                       \
    }                                                                                              \
    T clio_atomic_exchange_##N(volatile void* p, T v, int m) __asm__("__atomic_exchange_" #N);    \
    T clio_atomic_exchange_##N(volatile void* p, T v, int m)                                       \
    {                                                                                              \
        (void)m;                                                                                   \
        uint32_t s = clio_irq_save();                                                              \
        T old = *(volatile T*)p;                                                                   \
        *(volatile T*)p = v;                                                                       \
        clio_irq_restore(s);                                                                       \
        return old;                                                                                \
    }                                                                                              \
    bool clio_atomic_cas_##N(volatile void* p, void* expected, T desired, bool weak, int ms,     \
                             int mf) __asm__("__atomic_compare_exchange_" #N);                     \
    bool clio_atomic_cas_##N(volatile void* p, void* expected, T desired, bool weak, int ms,     \
                             int mf)                                                               \
    {                                                                                              \
        (void)weak;                                                                                \
        (void)ms;                                                                                  \
        (void)mf;                                                                                  \
        uint32_t s = clio_irq_save();                                                              \
        T cur = *(volatile T*)p;                                                                   \
        bool ok = cur == *(T*)expected;                                                            \
        if (ok)                                                                                    \
        {                                                                                          \
            *(volatile T*)p = desired;                                                             \
        }                                                                                          \
        else                                                                                       \
        {                                                                                          \
            *(T*)expected = cur;                                                                   \
        }                                                                                          \
        clio_irq_restore(s);                                                                       \
        return ok;                                                                                 \
    }

#define CLIO_ATOMIC_RMW(N, T, NAME, EXPR)                                                          \
    T clio_atomic_fetch_##NAME##_##N(volatile void* p, T v, int m)                                 \
        __asm__("__atomic_fetch_" #NAME "_" #N);                                                   \
    T clio_atomic_fetch_##NAME##_##N(volatile void* p, T v, int m)                                 \
    {                                                                                              \
        (void)m;                                                                                   \
        uint32_t s = clio_irq_save();                                                              \
        T old = *(volatile T*)p;                                                                   \
        *(volatile T*)p = (T)(EXPR);                                                               \
        clio_irq_restore(s);                                                                       \
        return old;                                                                                \
    }                                                                                              \
    T clio_atomic_##NAME##_fetch_##N(volatile void* p, T v, int m)                                 \
        __asm__("__atomic_" #NAME "_fetch_" #N);                                                   \
    T clio_atomic_##NAME##_fetch_##N(volatile void* p, T v, int m)                                 \
    {                                                                                              \
        (void)m;                                                                                   \
        uint32_t s = clio_irq_save();                                                              \
        T old = *(volatile T*)p;                                                                   \
        T nv = (T)(EXPR);                                                                          \
        *(volatile T*)p = nv;                                                                      \
        clio_irq_restore(s);                                                                       \
        return nv;                                                                                 \
    }

#define CLIO_ATOMIC_ALL(N, T)                                                                      \
    CLIO_ATOMIC_BASIC(N, T)                                                                        \
    CLIO_ATOMIC_RMW(N, T, add, old + v)                                                            \
    CLIO_ATOMIC_RMW(N, T, sub, old - v)                                                            \
    CLIO_ATOMIC_RMW(N, T, and, old & v)                                                            \
    CLIO_ATOMIC_RMW(N, T, or, old | v)                                                             \
    CLIO_ATOMIC_RMW(N, T, xor, old ^ v)                                                            \
    CLIO_ATOMIC_RMW(N, T, nand, ~(old & v))

CLIO_ATOMIC_ALL(1, uint8_t)
CLIO_ATOMIC_ALL(2, uint16_t)
CLIO_ATOMIC_ALL(4, uint32_t)
CLIO_ATOMIC_ALL(8, uint64_t)
