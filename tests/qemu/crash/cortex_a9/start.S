/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */

/* QEMU vexpress-a9 startup: vector table (VBAR), per-mode stacks, BSS, then board_start().
 * Abort and undefined vectors go straight to the clio::crash ARMv7-A entry stubs. */

    .syntax unified
    .arm

    .section .vectors, "ax", %progbits
    .balign 32
vectors:
    b       _start
    b       clio_crash_armv7a_undefined
    b       hang
    b       clio_crash_armv7a_prefetch_abort
    b       clio_crash_armv7a_data_abort
    b       hang
    b       hang
    b       hang

    .global _start
    .type _start, %function
_start:
    cpsid   if
    ldr     r0, =vectors
    mcr     p15, 0, r0, c12, c0, 0      /* VBAR */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #(1 << 13)          /* SCTLR.V = 0: vectors at VBAR */
    bic     r0, r0, #(1 << 30)          /* SCTLR.TE = 0: handlers in ARM state */
    mcr     p15, 0, r0, c1, c0, 0
    isb
    cps     #0x17
    ldr     sp, =__abt_stack_top
    cps     #0x1b
    ldr     sp, =__und_stack_top
    cps     #0x13
    ldr     sp, =__svc_stack_top
    ldr     r0, =__bss_start
    ldr     r1, =__bss_end
    mov     r2, #0
1:  cmp     r0, r1
    strlo   r2, [r0], #4
    blo     1b
    bl      board_start
hang:
    b       hang
    .size _start, . - _start

    .text
    /* Integer divide: Cortex-A9 implements no SDIV/UDIV, so this Thumb UDIV is an UNDEFINED
     * instruction in Thumb state (exercises the LR - 2 adjustment). r4 = SP, r5 = address. */
    .thumb
    .global trigger_div0
    .type trigger_div0, %function
    .thumb_func
trigger_div0:
    push    {r4, r5, r6, lr}
    mov     r4, sp
    ldr     r5, =1f
    movs    r0, #1
    movs    r1, #0
1:  .inst.w 0xfbb0f2f1                  /* udiv r2, r0, r1 */
    pop     {r4, r5, r6, pc}
    .size trigger_div0, . - trigger_div0
    .ltorg

    .arm
    .global trigger_mem
    .type trigger_mem, %function
trigger_mem:
    push    {r4, r5, r6, lr}
    mov     r4, sp
    ldr     r5, =1f
    ldr     r0, =0xCCCCCCCC
    ldr     r1, =0xDEADBEEF
1:  str     r1, [r0]
    pop     {r4, r5, r6, pc}
    .size trigger_mem, . - trigger_mem

    .global trigger_undef
    .type trigger_undef, %function
trigger_undef:
    push    {r4, r5, r6, lr}
    mov     r4, sp
    ldr     r5, =1f
1:  .inst   0xe7f000f0                  /* UDF #0 (ARM) */
    pop     {r4, r5, r6, pc}
    .size trigger_undef, . - trigger_undef
    .ltorg
