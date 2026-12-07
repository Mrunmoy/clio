/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */
/* Fault triggers in assembly so the compiler cannot reason about them. */
    .syntax unified
    .thumb
    .text
    .global clio_qemu_udiv_zero
    .thumb_func
clio_qemu_udiv_zero:
    movs    r0, #1
    movs    r1, #0
    udiv    r2, r0, r1
    bx      lr
    .global clio_qemu_bad_store
    .thumb_func
clio_qemu_bad_store:
    ldr     r0, =0xCCCCCCCC
    ldr     r1, =0xDEADBEEF
    str     r1, [r0]
    dsb
    bx      lr
    .global clio_qemu_undef
    .thumb_func
clio_qemu_undef:
    .short  0xDEFE
    bx      lr
    .ltorg
