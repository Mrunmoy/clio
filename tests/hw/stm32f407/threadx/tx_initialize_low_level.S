@ SPDX-License-Identifier: MIT
@ Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
@
@ Low-level Eclipse ThreadX initialization for STM32F407ZGT6 (Cortex-M4F @ 168 MHz).
@ Wires SysTick_Handler -> _tx_timer_interrupt at 1 kHz and initializes
@ _tx_thread_system_stack_ptr from _estack. PendSV_Handler is provided by
@ ThreadX's ports/cortex_m4/gnu/src/tx_thread_schedule.S.

    .global     _tx_thread_system_stack_ptr
    .global     _tx_initialize_unused_memory
    .global     _tx_timer_interrupt
    .global     _estack
    .global     _ebss

SYSTEM_CLOCK      =   168000000
SYSTICK_CYCLES    =   ((SYSTEM_CLOCK / 1000) - 1)
FLASH_VTOR_BASE   =   0x08000000

    .text
    .align 4
    .syntax unified
    .thumb

    .global  _tx_initialize_low_level
    .thumb_func
_tx_initialize_low_level:
    @ Disable interrupts during ThreadX initialization.
    CPSID   i

    @ Set base of unused memory past .bss (unused by static-allocation app).
    LDR     r0, =_tx_initialize_unused_memory
    LDR     r1, =_ebss
    ADD     r1, r1, #4
    STR     r1, [r0]

    @ Setup Vector Table Offset Register (SCB->VTOR = 0x08000000).
    MOV     r0, #0xE000E000
    LDR     r1, =FLASH_VTOR_BASE
    STR     r1, [r0, #0xD08]

    @ Set ThreadX system/ISR stack pointer to top of main stack (_estack).
    LDR     r0, =_tx_thread_system_stack_ptr
    LDR     r1, =_estack
    STR     r1, [r0]

    @ Ensure DWT->CYCCNT is enabled.
    LDR     r0, =0xE0001000
    LDR     r1, [r0]
    ORR     r1, r1, #1
    STR     r1, [r0]

    @ Configure SysTick for 1 kHz (168 MHz / 1000 - 1 = 167999).
    MOV     r0, #0xE000E000
    LDR     r1, =SYSTICK_CYCLES
    STR     r1, [r0, #0x14]         @ SYST_RVR
    MOV     r1, #0
    STR     r1, [r0, #0x18]         @ SYST_CVR (clear current value)
    MOV     r1, #0x7                @ CLKSOURCE | TICKINT | ENABLE
    STR     r1, [r0, #0x10]         @ SYST_CSR

    @ Configure system handler priorities:
    @   SHPR1 (MemManage, BusFault, UsageFault) = 0x00000000 (highest)
    @   SHPR2 (SVCall)                          = 0xFF000000 (lowest)
    @   SHPR3 (SysTick=0x40 [prio 4], PendSV=0xFF [prio 15, lowest])
    LDR     r1, =0x00000000
    STR     r1, [r0, #0xD18]
    LDR     r1, =0xFF000000
    STR     r1, [r0, #0xD1C]
    LDR     r1, =0x40FF0000
    STR     r1, [r0, #0xD20]

    BX      lr

    @ System Tick interrupt handler overriding weak SysTick_Handler in startup_stm32f407.cpp.
    .global  __tx_SysTickHandler
    .global  SysTick_Handler
    .thumb_func
__tx_SysTickHandler:
    .thumb_func
SysTick_Handler:
    PUSH    {r0, lr}
    BL      _tx_timer_interrupt
    POP     {r0, lr}
    BX      lr
