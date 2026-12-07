/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */
MEMORY
{
    FLASH (rx) : ORIGIN = 0x00000000, LENGTH = 0x00400000
    RAM (rwx)  : ORIGIN = 0x20000000, LENGTH = 0x00040000
}
ENTRY(reset_handler)
PROVIDE(__dso_handle = 0);
SECTIONS
{
    .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*)
              . = ALIGN(4); __init_array_start = .; KEEP(*(.init_array*)) __init_array_end = .; } > FLASH
    .note.gnu.build-id : { . = ALIGN(4); __build_id_note = .; KEEP(*(.note.gnu.build-id)) } > FLASH
    .ARM.exidx : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } > FLASH
    __data_load = LOADADDR(.data);
    .data : { __data_start = .; *(.data*) . = ALIGN(4); __data_end = .; } > RAM AT > FLASH
    .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); __bss_end = .; end = .; } > RAM
    __stack_top = ORIGIN(RAM) + LENGTH(RAM);
    __stack_bottom = __stack_top - 0x2000;
    ASSERT(end <= __stack_bottom, "RAM overflow: bss reaches the stack")
    clio_dict (INFO) : { KEEP(*(clio_dict)) }
}
