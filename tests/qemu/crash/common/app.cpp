// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Emulated fault test: installs clio::crash, triggers fault CLIO_QEMU_FAULT through a real
// exception entry, prints the text dump and the binary record as hex, then exits via semihosting.

#include "board.hpp"
#include "clio/crash/capture.hpp"
#include "clio/crash/store.hpp"
#include "semihost.hpp"

#include <cstdint>

extern "C" std::uint8_t __ram_start[];
extern "C" std::uint8_t __ram_end[];

namespace
{
alignas(8) std::uint8_t g_retained[1024];
clio::crash::emergency_store g_store;
clio::crash::memory_region g_regions[1];
clio::crash::capture_config g_cfg;
const std::uint8_t k_build_id[8] = {0xC1, 0x10, 0x00, 0x01, 0xDE, 0xAD, 0xBE, 0xEF};

void put(void*, char c) noexcept
{
    board_putc(c);
}

bool on_crash(void*, const clio::crash::crash_event& ev) noexcept
{
    board_puts("QEMU-TEST store_status=");
    board_puts(ev.store_status == clio::status::ok ? "ok" : "fail");
    board_puts(" nested=");
    board_puts(ev.nested ? "1" : "0");
    board_puts("\r\nQEMU-TEST END\r\n");
    semihost_exit(0);
}
} // namespace

int main()
{
    board_init();
    board_puts("QEMU-TEST BEGIN " CLIO_QEMU_BOARD " fault=");
    board_putc(static_cast<char>('0' + CLIO_QEMU_FAULT));
    board_puts("\r\n");

    clio::crash::store_config sc;
    sc.retained = {g_retained, sizeof g_retained};
    clio::crash::boot_scan scan;
    if (g_store.attach(sc, &scan) != clio::status::ok)
    {
        board_puts("QEMU-TEST store attach failed\r\n");
        semihost_exit(2);
    }
    g_regions[0].base = reinterpret_cast<std::uintptr_t>(__ram_start);
    g_regions[0].size = static_cast<std::uint64_t>(__ram_end - __ram_start);
    g_cfg.store = &g_store;
    g_cfg.regions = {g_regions, 1};
    g_cfg.max_snapshot = 64;
    g_cfg.output.put_char = &put;
    g_cfg.print_hex = true;
    g_cfg.boot_id = 0x1234;
    g_cfg.build_id = {k_build_id, sizeof k_build_id};
    g_cfg.on_crash = &on_crash;
    clio::crash::install(&g_cfg);
    board_enable_faults();
    board_trigger(CLIO_QEMU_FAULT);
    board_puts("QEMU-TEST no fault taken\r\n");
    semihost_exit(3);
}
