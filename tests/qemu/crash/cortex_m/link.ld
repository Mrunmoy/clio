/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */
/* QEMU mps2-an385/an386/an500: SSRAM1 at 0x00000000 (code), SSRAM2/3 at 0x20000000 (data).
 * RAM_SIZE comes from build_one.sh (--defsym): 256 KiB on mps2, 16 KiB on microbit (nRF51). */

ENTRY(reset_handler)
MEMORY
{
    CODE (rx)  : ORIGIN = 0x00000000, LENGTH = 1M
    RAM  (rwx) : ORIGIN = 0x20000000, LENGTH = RAM_SIZE
}
SECTIONS
{
    .vectors : { KEEP(*(.vectors)) } > CODE
    .text : { *(.text*) *(.rodata*) . = ALIGN(4); } > CODE
    .init_array : {
        __init_array_start = .;
        KEEP(*(.init_array*))
        __init_array_end = .;
    } > CODE
    .ARM.exidx : { *(.ARM.exidx*) } > CODE
    __data_load = LOADADDR(.data);
    .data : { . = ALIGN(4); __data_start = .; *(.data*) . = ALIGN(4); __data_end = .; } > RAM AT > CODE
    .bss (NOLOAD) : { . = ALIGN(4); __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > RAM
    /* Retained across warm reset: not loaded, not zeroed. */
    .noinit (NOLOAD) : { . = ALIGN(8); *(.noinit*) } > RAM
    __stack_top = ORIGIN(RAM) + LENGTH(RAM);
}
