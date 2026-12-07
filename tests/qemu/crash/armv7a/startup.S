/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */

/* QEMU vexpress-a9 startup: vector table (VBAR), per-mode stacks, .data/.bss, main. */

    .syntax unified
    .arm

    .section .vectors, "ax", %progbits
    .align 5
    .global clio_qemu_vectors
clio_qemu_vectors:
    b       reset_handler
    b       clio_crash_armv7a_undefined
    b       unexpected          /* SVC (semihosting is intercepted by QEMU) */
    b       clio_crash_armv7a_prefetch_abort
    b       data_abort_entry
    b       unexpected
    b       unexpected          /* IRQ */
    b       unexpected          /* FIQ */

    .section .text.reset_handler, "ax", %progbits
    .global reset_handler
    .type reset_handler, %function
reset_handler:
    ldr     r0, =clio_qemu_vectors
    mcr     p15, 0, r0, c12, c0, 0      /* VBAR */
    /* SCTLR.V = 0 (vectors at VBAR); keep MMU and caches off. */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #(1 << 13)
    mcr     p15, 0, r0, c1, c0, 0
    isb
    cps     #0x17                       /* ABT */
    ldr     sp, =__abt_stack_top
    cps     #0x1b                       /* UND */
    ldr     sp, =__und_stack_top
    cps     #0x1f                       /* SYS: the application runs here */
    ldr     sp, =__stack_top
    ldr     r0, =__data_load
    ldr     r1, =__data_start
    ldr     r2, =__data_end
1:  cmp     r1, r2
    ldrlo   r3, [r0], #4
    strlo   r3, [r1], #4
    blo     1b
    ldr     r1, =__bss_start
    ldr     r2, =__bss_end
    mov     r3, #0
2:  cmp     r1, r2
    strlo   r3, [r1], #4
    blo     2b
    bl      main
3:  b       3b
    .size reset_handler, . - reset_handler

unexpected:
    b       unexpected

    /* The alignment-fault test sets SCTLR.A. Clear it before capture runs (newlib and the
     * compiler may use unaligned accesses), preserving every register the stub records. */
data_abort_entry:
    stmfd   sp!, {r0}
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #2
    mcr     p15, 0, r0, c1, c0, 0
    isb
    ldmfd   sp!, {r0}
    b       clio_crash_armv7a_data_abort

    /* Fault triggers, in their own functions so symbolication names them. */
    .section .text.clio_qemu_a9_undef, "ax", %progbits
    .global clio_qemu_a9_undef
    .type clio_qemu_a9_undef, %function
clio_qemu_a9_undef:
    .word   0xe7f000f0                  /* UDF #0 (permanently undefined, ARM state) */
    bx      lr
    .size clio_qemu_a9_undef, . - clio_qemu_a9_undef

    .section .text.clio_qemu_a9_unaligned, "ax", %progbits
    .global clio_qemu_a9_unaligned
    .type clio_qemu_a9_unaligned, %function
clio_qemu_a9_unaligned:
    /* QEMU vexpress-a9 does not abort accesses to unmapped addresses, so the Data Abort is an
     * alignment fault: SCTLR.A = 1, then an unaligned LDR (DFSR alignment, DFAR valid). The
     * data abort vector clears SCTLR.A again before entering the capture stub. */
    mrc     p15, 0, r1, c1, c0, 0
    orr     r1, r1, #2
    mcr     p15, 0, r1, c1, c0, 0
    isb
    ldr     r0, [r0]
    bx      lr
    .size clio_qemu_a9_unaligned, . - clio_qemu_a9_unaligned

    .section .text.clio_qemu_a9_bkpt, "ax", %progbits
    .global clio_qemu_a9_bkpt
    .type clio_qemu_a9_bkpt, %function
clio_qemu_a9_bkpt:
    bkpt    #0x12                       /* Prefetch Abort, debug event */
    bx      lr
    .size clio_qemu_a9_bkpt, . - clio_qemu_a9_bkpt
