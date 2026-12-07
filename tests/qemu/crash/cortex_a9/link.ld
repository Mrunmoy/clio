/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */
/* QEMU vexpress-a9: DRAM at 0x60000000. */

ENTRY(_start)
SECTIONS
{
    . = 0x60010000;
    .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) . = ALIGN(4); }
    .init_array : {
        __init_array_start = .;
        KEEP(*(.init_array*))
        __init_array_end = .;
    }
    .ARM.exidx : { *(.ARM.exidx*) }
    .data : { *(.data*) . = ALIGN(4); }
    .bss (NOLOAD) : { . = ALIGN(4); __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; }
    .noinit (NOLOAD) : { . = ALIGN(8); *(.noinit*) }
    .stacks (NOLOAD) : {
        . = ALIGN(8);
        . += 0x4000; __svc_stack_top = .;
        . += 0x1000; __abt_stack_top = .;
        . += 0x1000; __und_stack_top = .;
    }
}
