/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */

/* ARMv6-M (Cortex-M0/M0+) HardFault entry. Same cortex_m_entry layout as armv7m_entry.S;
 * BASEPRI and FAULTMASK do not exist and are stored as 0. Thumb-1 only: r8-r11 are moved through
 * low registers. No emergency-stack switch: the handler runs on MSP. */

    .syntax unified
    .thumb

    .section .text.clio_crash_cortex_m_handler, "ax", %progbits
    .global clio_crash_cortex_m_handler
    .type clio_crash_cortex_m_handler, %function
    .thumb_func
clio_crash_cortex_m_handler:
    mrs     r0, msp
    mrs     r1, psp
    mrs     r2, control
    mrs     r3, ipsr
    sub     sp, sp, #64
    str     r0, [sp, #36]
    str     r1, [sp, #40]
    str     r2, [sp, #44]
    str     r3, [sp, #60]
    mov     r0, lr
    str     r0, [sp, #32]
    mrs     r0, primask
    str     r0, [sp, #48]
    movs    r0, #0
    str     r0, [sp, #52]
    str     r0, [sp, #56]
    mov     r0, sp
    stmia   r0!, {r4-r7}
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    mov     r7, r11
    stmia   r0!, {r4-r7}
    mov     r0, sp
    bl      clio_crash_cortex_m_fault
    cmp     r0, #0
    beq     3f
    add     r0, sp, #16
    ldmia   r0!, {r4-r7}
    mov     r8, r4
    mov     r9, r5
    mov     r10, r6
    mov     r11, r7
    mov     r0, sp
    ldmia   r0!, {r4-r7}
    ldr     r0, [sp, #32]
    mov     lr, r0
    ldr     r0, [sp, #36]
    mov     sp, r0
    bx      lr
3:  wfi
    b       3b
    .size clio_crash_cortex_m_handler, . - clio_crash_cortex_m_handler
