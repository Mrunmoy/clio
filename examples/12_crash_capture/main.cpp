// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 12: Crash capture record generation, retained emergency store, emergency text/hex
// output, post-reboot recovery, and host `clio crash` symbolication workflow.

#include "clio/crash/capture.hpp"
#include "clio/crash/output.hpp"
#include "clio/crash/record.hpp"
#include "clio/crash/store.hpp"

#include <cstdint>
#include <cstdio>

namespace
{

alignas(8) std::uint8_t g_crash_store_mem[2048];
alignas(8) std::uint32_t g_fake_stack[32];

std::uint64_t crash_clock(void*) noexcept
{
    return 987654321ULL;
}

std::uint32_t crash_context_id(void*) noexcept
{
    return 7U;
}

std::size_t crash_context_name(void*, std::uint32_t, char* dst, std::size_t cap) noexcept
{
    const char name[] = "control_loop";
    const std::size_t n = (sizeof(name) - 1U) < cap ? (sizeof(name) - 1U) : cap;
    for (std::size_t i = 0; i < n; ++i)
    {
        dst[i] = name[i];
    }
    return n;
}

void emergency_putc(void*, char c) noexcept
{
    std::fputc(static_cast<unsigned char>(c), stdout);
}

void emergency_flush(void*) noexcept
{
    std::fflush(stdout);
}

struct crash_verdict
{
    bool called = false;
    bool nested = false;
    std::size_t slot = 0;
    std::size_t record_len = 0;
};

bool on_crash_cb(void* ctx, const clio::crash::crash_event& ev) noexcept
{
    auto* v = static_cast<crash_verdict*>(ctx);
    v->called = true;
    v->nested = ev.nested;
    v->slot = ev.slot;
    v->record_len = ev.record.size;
    return false; // do not attempt to resume
}

} // namespace

int main(int argc, char** argv)
{
    // Populate a synthetic stack region so stack snapshotting can safely read allowlisted memory.
    for (std::uint32_t i = 0; i < 32U; ++i)
    {
        g_fake_stack[i] = 0x08001001U + i * 4U;
    }

    clio::crash::emergency_store store;
    clio::crash::store_config scfg{};
    scfg.retained = {g_crash_store_mem, sizeof g_crash_store_mem};
    scfg.cores = 1U;
    scfg.slots_per_core = 2U;
    clio::crash::boot_scan scan1{};
    if (!clio::ok(store.attach(scfg, &scan1)))
    {
        std::fprintf(stderr, "emergency_store::attach failed\n");
        return 1;
    }

    const clio::crash::memory_region allowlist[1] = {
        {reinterpret_cast<std::uintptr_t>(g_fake_stack), sizeof g_fake_stack, nullptr},
    };
    const std::uint8_t build_id[8] = {0xC1, 0x10, 0x00, 0x12, 0x20, 0x26, 0x00, 0x12};

    crash_verdict verdict{};
    clio::crash::capture_config cfg{};
    cfg.store = &store;
    cfg.regions = {allowlist, 1U};
    cfg.max_snapshot = 64U;
    cfg.output = {&emergency_putc, &emergency_flush, nullptr, 16384U};
    cfg.print_hex = true;
    cfg.clock = {&crash_clock, nullptr,
                 clio::clock_domain{0, clio::clock_kind::monotonic,
                                    clio::sync_state::unsynchronised, 64, 1000000, 0}};
    cfg.boot_id = 42U;
    cfg.context = {&crash_context_id, nullptr, nullptr, nullptr};
    cfg.build_id = {build_id, sizeof build_id};
    cfg.context_name = &crash_context_name;
    cfg.on_crash = &on_crash_cb;
    cfg.on_crash_ctx = &verdict;

    clio::crash::install(&cfg);

    // Populate a realistic Cortex-M HardFault / precise BusFault report.
    clio::crash::fault_report report{};
    report.arch = clio::crash::arch_id::armv7em;
    report.kind = clio::crash::fault_kind::busfault;
    report.flags = clio::crash::flag::frame_valid;
    report.core = 0U;
    report.pc = 0x08001234ULL;
    report.sp_valid = true;
    report.sp = reinterpret_cast<std::uintptr_t>(&g_fake_stack[4]);
    report.snapshot_start = report.sp;
    report.note = "precise data bus error on peripheral register";

    report.add_register(clio::crash::reg_m::r0, 0x20000000ULL);
    report.add_register(clio::crash::reg_m::sp, report.sp);
    report.add_register(clio::crash::reg_m::lr, 0x080011E9ULL);
    report.add_register(clio::crash::reg_m::pc, report.pc);
    report.add_register(clio::crash::reg_m::xpsr, 0x61000000ULL);
    report.add_register(clio::crash::reg_m::exc_return, 0xFFFFFFFDULL);
    report.add_status(clio::crash::fsr_m::cfsr, 0x00008200U); // PRECISERR | BFARVALID
    report.add_status(clio::crash::fsr_m::hfsr, 0x40000000U); // FORCED
    report.add_address(0x40023C00ULL, clio::crash::address_source::bfar);

    (void)clio::crash::handle_fault(report);
    clio::crash::install(nullptr);

    // Simulate post-reboot recovery: a fresh emergency_store attaches to the retained RAM.
    clio::crash::emergency_store reboot_store;
    clio::crash::boot_scan scan2{};
    if (!clio::ok(reboot_store.attach(scfg, &scan2)))
    {
        return 1;
    }

    clio::bytes_view recovered{};
    if (!clio::ok(reboot_store.read(verdict.slot, recovered)))
    {
        std::fprintf(stderr, "reboot_store.read failed\n");
        return 1;
    }
    clio::crash::record_header hdr{};
    if (!clio::ok(clio::crash::validate(recovered, &hdr)))
    {
        std::fprintf(stderr, "crash::validate failed\n");
        return 1;
    }

    if (argc > 1)
    {
        std::FILE* fp = std::fopen(argv[1], "wb");
        if (fp == nullptr)
        {
            return 1;
        }
        if (std::fwrite(recovered.data, 1, recovered.size, fp) != recovered.size)
        {
            std::fclose(fp);
            return 1;
        }
        if (std::fclose(fp) != 0)
        {
            return 1;
        }
    }

    if (!clio::ok(reboot_store.mark_persisted(verdict.slot)))
    {
        return 1;
    }

    std::printf("Summary: captured=%u recovered_bytes=%zu seq=%u\n", scan2.captured, recovered.size,
                hdr.sequence);
    return (verdict.called && !verdict.nested && scan2.captured == 1U &&
            recovered.size == verdict.record_len)
               ? 0
               : 1;
}
