/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */
MEMORY
{
    RAM (rwx) : ORIGIN = 0x60010000, LENGTH = 0x00100000
}
ENTRY(reset_handler)
SECTIONS
{
    .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) . = ALIGN(4); } > RAM
    .ARM.exidx : { *(.ARM.exidx*) } > RAM
    __data_load = LOADADDR(.data);
    .data : { __data_start = .; *(.data*) . = ALIGN(4); __data_end = .; } > RAM
    .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > RAM
    .stacks (NOLOAD) : {
        . = ALIGN(8); . += 0x800; __und_stack_top = .;
        . += 0x800; __abt_stack_top = .;
        . += 0x2000; __stack_top = .;
    } > RAM
    clio_dict (INFO) : { KEEP(*(clio_dict)) }
    __ram_start = ORIGIN(RAM);
    __ram_end = ORIGIN(RAM) + LENGTH(RAM);
}
