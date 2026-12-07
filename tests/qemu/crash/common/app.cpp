// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Emulated fault test: capture a real exception with clio::crash, print the text dump and the hex
// record, then exit (div0), warm-reset and print the retained record (mem, where supported), or
// resume past the faulting instruction (undef). Selected at build time by CLIO_QEMU_FAULT.

#include "board.hpp"
#include "clio/crash/capture.hpp"
#include "clio/crash/output.hpp"

#include <cstdint>

#ifndef CLIO_QEMU_FAULT
#error "define CLIO_QEMU_FAULT (1 div0, 2 mem, 3 undef)"
#endif

namespace
{
using namespace clio::crash;
constexpr auto k_fault = static_cast<test_fault>(CLIO_QEMU_FAULT);
constexpr std::uint32_t k_boot_magic = 0xB007C0DEU;

[[gnu::section(".noinit")]] alignas(8) std::uint8_t g_retained[4096];
[[gnu::section(".noinit")]] std::uint32_t g_boot_magic;
[[gnu::section(".noinit")]] std::uint32_t g_boot_count;

emergency_store g_store;
capture_config g_cfg;
const std::uint8_t k_build_id[8] = {0xC1, 0x10, 0xC8, 0x45, 0x00, 0x00, 0x00, 0x01};

void put(void*, char c) noexcept
{
    board_put_char(c);
}

void print(const char* s) noexcept
{
    while (*s != '\0')
    {
        board_put_char(*s++);
    }
}

void print_dec(std::uint32_t v) noexcept
{
    char b[10];
    int n = 0;
    do
    {
        b[n++] = static_cast<char>('0' + v % 10U);
        v /= 10U;
    } while (v != 0);
    while (n > 0)
    {
        board_put_char(b[--n]);
    }
}

std::uint32_t freeze(void*) noexcept
{
    return 42;
}

std::uint32_t context_id(void*) noexcept
{
    return 1;
}

std::size_t context_name(void*, std::uint32_t, char* dst, std::size_t cap) noexcept
{
    const char n[] = "main";
    std::size_t i = 0;
    for (; i < cap && n[i] != '\0'; ++i)
    {
        dst[i] = n[i];
    }
    return i;
}

bool on_crash(void*, const crash_event& ev) noexcept
{
    print("CLIO-CALLBACK nested=");
    print_dec(ev.nested ? 1U : 0U);
    print(" store=");
    print_dec(static_cast<std::uint32_t>(ev.store_status));
    print(" slot=");
    print_dec(static_cast<std::uint32_t>(ev.slot));
    print("\r\n");
    if (k_fault == test_fault::undef)
    {
        return board_skip_faulting_instruction(ev);
    }
    if (k_fault == test_fault::mem && board_reset())
    {
        for (;;)
        {
        }
    }
    board_exit(0);
}
} // namespace

int main()
{
    board_init();
    if (g_boot_magic != k_boot_magic)
    {
        g_boot_magic = k_boot_magic;
        g_boot_count = 0;
    }
    ++g_boot_count;

    store_config sc;
    sc.retained = {g_retained, sizeof g_retained};
    sc.slots_per_core = 2;
    boot_scan scan;
    const clio::status st = g_store.attach(sc, &scan);
    print("CLIO-BOOT n=");
    print_dec(g_boot_count);
    print(" attach=");
    print_dec(static_cast<std::uint32_t>(st));
    print(" captured=");
    print_dec(scan.captured);
    print(" invalid=");
    print_dec(scan.invalid);
    print("\r\n");

    g_cfg.output.put_char = &put;
    g_cfg.print_hex = true;
    if (scan.captured != 0)
    {
        for (std::size_t i = 0; i < g_store.slot_count(); ++i)
        {
            clio::bytes_view rec;
            if (g_store.read(i, rec) == clio::status::ok)
            {
                print("CLIO-RETAINED slot=");
                print_dec(static_cast<std::uint32_t>(i));
                print("\r\n");
                write_text(rec, g_cfg.output);
                write_hex(rec, g_cfg.output);
                g_store.mark_persisted(i);
                g_store.clear(i);
            }
        }
        board_exit(0);
    }
    if (g_boot_count > 1)
    {
        print("CLIO-RETAINED-MISSING\r\n");
        board_exit(3);
    }

    g_cfg.store = &g_store;
    g_cfg.regions = {&k_board_ram, 1};
    g_cfg.max_snapshot = 64;
    g_cfg.build_id = {k_build_id, sizeof k_build_id};
    g_cfg.context.context_id = &context_id;
    g_cfg.context_name = &context_name;
    g_cfg.freeze_flight_recorder = &freeze;
    g_cfg.on_crash = &on_crash;
    install(&g_cfg);
    board_enable_fault_traps();

    print("CLIO-TRIGGER fault=");
    print_dec(static_cast<std::uint32_t>(k_fault));
    print("\r\n");
    switch (k_fault)
    {
        case test_fault::div0: trigger_div0(); break;
        case test_fault::mem: trigger_mem(); break;
        case test_fault::undef: trigger_undef(); break;
    }
    print("CLIO-RESUMED\r\n");
    board_exit(k_fault == test_fault::undef ? 0 : 2);
}
