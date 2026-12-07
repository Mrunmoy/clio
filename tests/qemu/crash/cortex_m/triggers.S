/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */

/* Fault triggers. r4 = SP just before the faulting instruction, r5 = its address, so the
 * captured record can be checked against ground truth (r4/r5 are captured by the entry stub). */

    .syntax unified
    .thumb
    .text

    /* UDIV by zero with CCR.DIV_0_TRP set, on a 4-mod-8 SP (forces the xPSR[9] stack pad). */
    .global trigger_div0
    .type trigger_div0, %function
    .thumb_func
trigger_div0:
#if defined(__ARM_ARCH_6M__)
    bx      lr                          /* ARMv6-M has no divide instruction */
#endif
    push    {r4, r5, r6, lr}
    sub     sp, sp, #4
    mov     r4, sp
    ldr     r5, =1f
    movs    r0, #1
    movs    r1, #0
1:  .inst.w 0xfbb0f2f1                  /* udiv r2, r0, r1 */
    add     sp, sp, #4
    pop     {r4, r5, r6, pc}
    .size trigger_div0, . - trigger_div0

    /* Store to an unmapped address: precise BusFault with BFAR. */
    .global trigger_mem
    .type trigger_mem, %function
    .thumb_func
trigger_mem:
    push    {r4, r5, r6, lr}
    mov     r4, sp
    ldr     r5, =1f
    ldr     r0, =0xCCCCCCCC
    ldr     r1, =0xDEADBEEF
1:  str     r1, [r0]
    pop     {r4, r5, r6, pc}
    .size trigger_mem, . - trigger_mem

    /* Permanently undefined instruction. With an FPU, touch S0 first so the exception stacks the
     * extended (FP) frame. The handler resumes after the UDF. */
    .global trigger_undef
    .type trigger_undef, %function
    .thumb_func
trigger_undef:
    push    {r4, r5, r6, lr}
#if defined(__ARM_FP)
    vmov    s0, r0
#endif
    mov     r4, sp
    ldr     r5, =1f
1:  .short  0xDEFE
    pop     {r4, r5, r6, pc}
    .size trigger_undef, . - trigger_undef
    .ltorg

    /* Emergency stack for clio_crash_cortex_m_handler (weak references in armv7m_entry.S). */
    .bss
    .balign 8
    .global clio_crash_emergency_stack_bottom
    .global clio_crash_emergency_stack_top
clio_crash_emergency_stack_bottom:
    .space  2048
clio_crash_emergency_stack_top:
