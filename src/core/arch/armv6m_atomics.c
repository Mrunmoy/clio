/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
 *
 * Interrupt-masking atomic library functions for single-core Cortex-M targets:
 *   - ARMv6-M (Cortex-M0/M0+/M1): provides 1, 2, 4, and 8-byte __atomic_*_N (no LDREX/STREX).
 *   - ARMv7-M / ARMv7E-M (Cortex-M3/M4/M7) with CLIO_ATOMIC64_ONLY=1: provides 8-byte
 *     __atomic_*_8 only (no LDREXD/STREXD), leaving 1/2/4-byte ops as hardware LDREX/STREX.
 *
 * Contracts and restrictions:
 *   1. Single-core only: PRIMASK masks interrupts only on the executing core. Multi-core
 *      Cortex-M systems sharing Clio memory MUST NOT link this file and must provide
 *      hardware-spinlock __atomic_* implementations.
 *   2. Exception-context restriction: PRIMASK masks configurable-priority exceptions (IRQ,
 *      SysTick, PendSV, SVCall), NOT NMI or HardFault. NMI/HardFault handlers must never
 *      invoke normal ring/flight-recorder paths relying on PRIMASK atomics; use Clio's
 *      emergency crash path instead.
 *   3. Memory ordering: compiler reordering is prevented by "memory" clobbers on PRIMASK
 *      save/restore and barrier instructions; architectural ordering honors the supplied
 *      memory-order arguments via DMB before release/acq_rel/seq_cst and after
 *      acquire/consume/acq_rel/seq_cst operations.
 *
 * The functions are defined under private names and bound to the libatomic names with asm
 * labels, so the compiler's built-in declarations of __atomic_* are not redeclared.
 */

#if !defined(__ARM_ARCH_6M__) && !defined(__ARM_ARCH_7M__) && !defined(__ARM_ARCH_7EM__)
#error "Clio PRIMASK atomics are restricted to single-core ARMv6-M/ARMv7-M/ARMv7E-M (Cortex-M)."
#endif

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

static inline void clio_barrier_before(int memorder)
{
    if (memorder == __ATOMIC_RELEASE || memorder == __ATOMIC_ACQ_REL ||
        memorder == __ATOMIC_SEQ_CST)
    {
        __asm__ volatile("dmb" : : : "memory");
    }
}

static inline void clio_barrier_after(int memorder)
{
    if (memorder == __ATOMIC_ACQUIRE || memorder == __ATOMIC_CONSUME ||
        memorder == __ATOMIC_ACQ_REL || memorder == __ATOMIC_SEQ_CST)
    {
        __asm__ volatile("dmb" : : : "memory");
    }
}

#define CLIO_ATOMIC_BASIC(N, T)                                                                    \
    T clio_atomic_load_##N(const volatile void* p, int m) __asm__("__atomic_load_" #N);            \
    T clio_atomic_load_##N(const volatile void* p, int m)                                          \
    {                                                                                              \
        uint32_t s = clio_irq_save();                                                              \
        T v = *(const volatile T*)p;                                                               \
        clio_barrier_after(m);                                                                     \
        clio_irq_restore(s);                                                                       \
        return v;                                                                                  \
    }                                                                                              \
    void clio_atomic_store_##N(volatile void* p, T v, int m) __asm__("__atomic_store_" #N);        \
    void clio_atomic_store_##N(volatile void* p, T v, int m)                                       \
    {                                                                                              \
        clio_barrier_before(m);                                                                    \
        uint32_t s = clio_irq_save();                                                              \
        *(volatile T*)p = v;                                                                       \
        if (m == __ATOMIC_SEQ_CST)                                                                 \
        {                                                                                          \
            __asm__ volatile("dmb" : : : "memory");                                                \
        }                                                                                          \
        clio_irq_restore(s);                                                                       \
    }                                                                                              \
    T clio_atomic_exchange_##N(volatile void* p, T v, int m) __asm__("__atomic_exchange_" #N);     \
    T clio_atomic_exchange_##N(volatile void* p, T v, int m)                                       \
    {                                                                                              \
        clio_barrier_before(m);                                                                    \
        uint32_t s = clio_irq_save();                                                              \
        T old = *(volatile T*)p;                                                                   \
        *(volatile T*)p = v;                                                                       \
        clio_barrier_after(m);                                                                     \
        clio_irq_restore(s);                                                                       \
        return old;                                                                                \
    }                                                                                              \
    bool clio_atomic_cas_##N(volatile void* p, void* expected, T desired, int ms,                  \
                             int mf) __asm__("__atomic_compare_exchange_" #N);                     \
    bool clio_atomic_cas_##N(volatile void* p, void* expected, T desired, int ms, int mf)          \
    {                                                                                              \
        clio_barrier_before(ms);                                                                   \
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
        clio_barrier_after(ok ? ms : mf);                                                          \
        clio_irq_restore(s);                                                                       \
        return ok;                                                                                 \
    }

#define CLIO_ATOMIC_RMW(N, T, NAME, EXPR)                                                          \
    T clio_atomic_fetch_##NAME##_##N(volatile void* p, T v,                                        \
                                     int m) __asm__("__atomic_fetch_" #NAME "_" #N);               \
    T clio_atomic_fetch_##NAME##_##N(volatile void* p, T v, int m)                                 \
    {                                                                                              \
        clio_barrier_before(m);                                                                    \
        uint32_t s = clio_irq_save();                                                              \
        T old = *(volatile T*)p;                                                                   \
        *(volatile T*)p = (T)(EXPR);                                                               \
        clio_barrier_after(m);                                                                     \
        clio_irq_restore(s);                                                                       \
        return old;                                                                                \
    }                                                                                              \
    T clio_atomic_##NAME##_fetch_##N(volatile void* p, T v,                                        \
                                     int m) __asm__("__atomic_" #NAME "_fetch_" #N);               \
    T clio_atomic_##NAME##_fetch_##N(volatile void* p, T v, int m)                                 \
    {                                                                                              \
        clio_barrier_before(m);                                                                    \
        uint32_t s = clio_irq_save();                                                              \
        T old = *(volatile T*)p;                                                                   \
        T nv = (T)(EXPR);                                                                          \
        *(volatile T*)p = nv;                                                                      \
        clio_barrier_after(m);                                                                     \
        clio_irq_restore(s);                                                                       \
        return nv;                                                                                 \
    }

#define CLIO_ATOMIC_ALL(N, T)                                                                      \
    CLIO_ATOMIC_BASIC(N, T)                                                                        \
    CLIO_ATOMIC_RMW(N, T, add, old + v)                                                            \
    CLIO_ATOMIC_RMW(N, T, sub, old - v)                                                            \
    CLIO_ATOMIC_RMW(N, T, and, old& v)                                                             \
    CLIO_ATOMIC_RMW(N, T, or, old | v)                                                             \
    CLIO_ATOMIC_RMW(N, T, xor, old ^ v)                                                            \
    CLIO_ATOMIC_RMW(N, T, nand, ~(old & v))

#ifndef CLIO_ATOMIC64_ONLY
CLIO_ATOMIC_ALL(1, uint8_t)
CLIO_ATOMIC_ALL(2, uint16_t)
CLIO_ATOMIC_ALL(4, uint32_t)
#endif
CLIO_ATOMIC_ALL(8, uint64_t)
