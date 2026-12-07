/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */

/*
 * Example GNU ld fragment: a NOLOAD section for the Clio flight-recorder region.
 *
 * NOLOAD keeps the startup code from zeroing or initialising the region, so its contents
 * survive a reset that keeps RAM powered (see docs/FLIGHT_RECORDER.md for which resets do).
 * Place it in a RAM bank that the boot ROM / startup code does not touch, and outside the
 * ranges .bss/.data/the heap/stacks can grow into.
 *
 * Usage: INCLUDE this file inside SECTIONS { } of the board linker script, after defining a
 * memory region named RETAINED (or edit the region name), e.g. for an STM32F4:
 *
 *   MEMORY
 *   {
 *     FLASH    (rx)  : ORIGIN = 0x08000000, LENGTH = 1024K
 *     RAM      (rwx) : ORIGIN = 0x20000000, LENGTH = 112K
 *     RETAINED (rw)  : ORIGIN = 0x2001C000, LENGTH = 16K    (SRAM2)
 *   }
 *
 * Not verified on hardware.
 */

.clio_retained (NOLOAD) : ALIGN(8)
{
    __clio_retained_start = .;
    KEEP(*(.clio_retained .clio_retained.*))
    . = ALIGN(8);
    __clio_retained_end = .;
} > RETAINED

/*
 * C++ side:
 *
 *   alignas(8) __attribute__((section(".clio_retained")))
 *   static std::uint8_t g_fr_region[clio::flight_recorder::region_size(8 * 1024)];
 *
 *   clio::flight_recorder::recorder g_fr;
 *   void boot()
 *   {
 *       clio::flight_recorder::attach_result r{};
 *       if (g_fr.attach({g_fr_region, sizeof(g_fr_region)}, &r) == clio::status::ok)
 *       {
 *           export_previous_boot(g_fr.region()); // e.g. into the journal
 *           (void)g_fr.clear(new_boot_id);
 *       }
 *       else
 *       {
 *           (void)g_fr.format({g_fr_region, sizeof(g_fr_region)}, cfg); // explicit policy
 *       }
 *   }
 */
