/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */

/* ARMv7-A Data Abort / Prefetch Abort / Undefined Instruction entry. Runs on the exception
 * mode's own stack (ABT or UND; startup must set it, 8-byte aligned, >= 1.5 KiB). Builds a
 * clio::crash::armv7a_entry (80 bytes) and calls clio_crash_armv7a_fault(entry). LR is passed
 * unadjusted; the C side subtracts the architected offset using SPSR.T. */

    .syntax unified
    .arm

    .section .text.clio_crash_armv7a, "ax", %progbits

    .global clio_crash_armv7a_data_abort
    .type clio_crash_armv7a_data_abort, %function
clio_crash_armv7a_data_abort:
    sub     sp, sp, #80
    stmia   sp, {r0-r12}
    mov     r0, #5
    b       clio_crash_armv7a_common
    .size clio_crash_armv7a_data_abort, . - clio_crash_armv7a_data_abort

    .global clio_crash_armv7a_prefetch_abort
    .type clio_crash_armv7a_prefetch_abort, %function
clio_crash_armv7a_prefetch_abort:
    sub     sp, sp, #80
    stmia   sp, {r0-r12}
    mov     r0, #6
    b       clio_crash_armv7a_common
    .size clio_crash_armv7a_prefetch_abort, . - clio_crash_armv7a_prefetch_abort

    .global clio_crash_armv7a_undefined
    .type clio_crash_armv7a_undefined, %function
clio_crash_armv7a_undefined:
    sub     sp, sp, #80
    stmia   sp, {r0-r12}
    mov     r0, #7
    b       clio_crash_armv7a_common
    .size clio_crash_armv7a_undefined, . - clio_crash_armv7a_undefined

    .type clio_crash_armv7a_common, %function
clio_crash_armv7a_common:
    str     lr, [sp, #52]
    str     r0, [sp, #72]           /* kind in [sp, #72]; zeroes banked_valid [sp, #73] */
    mrs     r0, spsr
    str     r0, [sp, #56]
    mrs     r4, cpsr
    and     r1, r0, #0x1f
    cmp     r1, #0x10
    moveq   r1, #0x1f               /* USR shares the SYS register bank */
    mov     r5, #0
    mov     r6, #0
    mov     r7, #0
    /* Only switch to FIQ, IRQ, SVC, ABT, UND or SYS (mask 0x888E over mode - 0x10). */
    sub     r2, r1, #0x10
    cmp     r2, #15
    bhi     1f
    mov     r3, #1
    lsl     r3, r3, r2
    ldr     r2, =0x888E
    tst     r3, r2
    beq     1f
    bic     r2, r4, #0x1f
    orr     r2, r2, r1
    orr     r2, r2, #0xc0           /* keep IRQ and FIQ masked */
    msr     cpsr_c, r2
    mov     r5, sp
    mov     r6, lr
    cmp     r1, #0x1f
    mrsne   r7, spsr
    msr     cpsr_c, r4
    and     r2, r4, #0x1f
    cmp     r1, r2
    addeq   r5, r5, #80             /* same-mode nested fault: undo our sub sp, sp, #80 */
    mov     r2, #1
    strb    r2, [sp, #73]           /* banked_valid = 1 */
1:  str     r5, [sp, #60]
    str     r6, [sp, #64]
    str     r7, [sp, #68]
    mov     r0, sp
    bl      clio_crash_armv7a_fault
    cmp     r0, #0
    beq     2f
    ldr     r0, [sp, #56]
    msr     spsr_cxsf, r0
    ldr     lr, [sp, #76]
    ldmia   sp, {r0-r12}
    add     sp, sp, #80
    movs    pc, lr
2:  wfi
    b       2b
    .size clio_crash_armv7a_common, . - clio_crash_armv7a_common
    .ltorg
