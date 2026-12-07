/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */

/* ARMv7-M / ARMv7E-M fault entry. Builds a clio::crash::cortex_m_entry (64 bytes) on the
 * handler stack and calls clio_crash_cortex_m_fault(entry). Use for HardFault, MemManage,
 * BusFault, UsageFault and NMI vectors.
 *
 * If weak symbols clio_crash_emergency_stack_bottom/top are defined and MSP lies outside
 * [bottom, top], the handler switches to that stack first, so an MSP overflow does not make the
 * handler fault again. MSP is restored on resume. */

    .syntax unified
    .thumb
    .weak clio_crash_emergency_stack_bottom
    .weak clio_crash_emergency_stack_top

    .section .text.clio_crash_cortex_m_handler, "ax", %progbits
    .global clio_crash_cortex_m_handler
    .type clio_crash_cortex_m_handler, %function
    .thumb_func
clio_crash_cortex_m_handler:
    mrs     r0, msp
    mrs     r1, psp
    mrs     r2, control
    ldr     r3, =clio_crash_emergency_stack_bottom
    adds    r3, r3, #64
    cmp     sp, r3
    blo     1f
    ldr     r3, =clio_crash_emergency_stack_top
    cmp     sp, r3
    bls     2f
1:  ldr     r3, =clio_crash_emergency_stack_top
    cbz     r3, 2f
    mov     sp, r3
2:  mov     r3, sp
    bic     r3, r3, #7
    mov     sp, r3
    mrs     r3, ipsr
    sub     sp, sp, #64
    stmia   sp, {r4-r11}
    str     lr, [sp, #32]
    str     r0, [sp, #36]
    str     r1, [sp, #40]
    str     r2, [sp, #44]
    str     r3, [sp, #60]
    mrs     r0, primask
    str     r0, [sp, #48]
    mrs     r0, basepri
    str     r0, [sp, #52]
    mrs     r0, faultmask
    str     r0, [sp, #56]
    mov     r0, sp
    bl      clio_crash_cortex_m_fault
    cbz     r0, 3f
    ldmia   sp, {r4-r11}
    ldr     lr, [sp, #32]
    ldr     r0, [sp, #36]
    mov     sp, r0
    bx      lr
3:  wfi
    b       3b
    .size clio_crash_cortex_m_handler, . - clio_crash_cortex_m_handler
    .ltorg
