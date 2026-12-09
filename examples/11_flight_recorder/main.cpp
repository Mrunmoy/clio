// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 11: Flight recorder triggering, post-trigger freezing, snapshot export, and
// retained-memory warm-reset recovery (both frozen and recording-at-reset paths).

#include "clio/flight_recorder/recorder.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{

constexpr std::size_t k_data_cap = 1024U;
alignas(8) std::uint8_t g_retained_ram[clio::flight_recorder::region_size(k_data_cap)];
alignas(8) std::uint8_t g_snapshot_buf[clio::flight_recorder::region_size(k_data_cap)];

} // namespace

int main()
{
    const std::uint8_t build_id[8] = {0xC1, 0x10, 0x00, 0x11, 0x20, 0x26, 0x00, 0x11};

    clio::flight_recorder::config cfg{};
    cfg.overflow = clio::flight_recorder::policy::overwrite_oldest;
    cfg.boot_id = 100U;
    cfg.build_id = {build_id, sizeof build_id};
    cfg.clock = clio::clock_domain{
        0, clio::clock_kind::monotonic, clio::sync_state::unsynchronised, 64, 1000000, 0};
    cfg.trigger_level = clio::level::error;
    cfg.post_trigger_records = 2U;
    cfg.nonce = 0x12345678U;

    // --- Boot 1: Format retained region, record pre-trigger history, trigger on ERROR, freeze ---
    clio::flight_recorder::recorder rec_boot1;
    if (!clio::ok(rec_boot1.format({g_retained_ram, sizeof g_retained_ram}, cfg)))
    {
        std::fprintf(stderr, "flight_recorder::format failed\n");
        return 1;
    }

    const char pre1[] = "pre-trigger sample 1";
    const char pre2[] = "pre-trigger sample 2";
    const char trig[] = "TRIGGER: bus voltage collapsed";
    const char post1[] = "post-trigger frame 1";
    const char post2[] = "post-trigger frame 2";
    const char after[] = "after freeze (must be rejected)";

    if (!clio::ok(rec_boot1.append({reinterpret_cast<const std::uint8_t*>(pre1), sizeof(pre1) - 1U},
                                   clio::level::info)) ||
        !clio::ok(rec_boot1.append({reinterpret_cast<const std::uint8_t*>(pre2), sizeof(pre2) - 1U},
                                   clio::level::info)) ||
        !clio::ok(rec_boot1.append({reinterpret_cast<const std::uint8_t*>(trig), sizeof(trig) - 1U},
                                   clio::level::error)) ||
        !clio::ok(
            rec_boot1.append({reinterpret_cast<const std::uint8_t*>(post1), sizeof(post1) - 1U},
                             clio::level::warning)) ||
        !clio::ok(rec_boot1.append(
            {reinterpret_cast<const std::uint8_t*>(post2), sizeof(post2) - 1U}, clio::level::info)))
    {
        std::fprintf(stderr, "unexpected append failure before freeze\n");
        return 1;
    }

    if (!rec_boot1.frozen())
    {
        std::fprintf(stderr, "expected flight recorder to freeze after post-trigger window\n");
        return 1;
    }

    // Appending after freeze must be rejected (status::disabled).
    const clio::status post_freeze_st = rec_boot1.append(
        {reinterpret_cast<const std::uint8_t*>(after), sizeof(after) - 1U}, clio::level::info);
    if (post_freeze_st != clio::status::disabled)
    {
        std::fprintf(stderr, "expected status::disabled after freeze\n");
        return 1;
    }

    std::size_t snap_bytes = 0U;
    if (!clio::ok(rec_boot1.snapshot({g_snapshot_buf, sizeof g_snapshot_buf}, snap_bytes)))
    {
        std::fprintf(stderr, "snapshot failed\n");
        return 1;
    }
    const clio::flight_recorder::stats st1 = rec_boot1.get_stats();

    // --- Boot 2: Simulate warm reset; attach() discovers the already-frozen retained image ---
    clio::flight_recorder::recorder rec_boot2;
    clio::flight_recorder::attach_result ar_frozen{};
    if (!clio::ok(rec_boot2.attach({g_retained_ram, sizeof g_retained_ram}, &ar_frozen)))
    {
        std::fprintf(stderr, "attach (frozen) failed\n");
        return 1;
    }

    // Clear for boot 2, record without freezing, then simulate an unexpected watchdog reset.
    if (!clio::ok(rec_boot2.clear(101U)))
    {
        return 1;
    }
    const char live[] = "live record right before unexpected reset";
    if (!clio::ok(rec_boot2.append({reinterpret_cast<const std::uint8_t*>(live), sizeof(live) - 1U},
                                   clio::level::info)))
    {
        return 1;
    }

    // --- Boot 3: attach() detects un-frozen retained history and freezes it as `recovered` ---
    clio::flight_recorder::recorder rec_boot3;
    clio::flight_recorder::attach_result ar_reset{};
    if (!clio::ok(rec_boot3.attach({g_retained_ram, sizeof g_retained_ram}, &ar_reset)))
    {
        std::fprintf(stderr, "attach (recovered) failed\n");
        return 1;
    }

    const clio::flight_recorder::stats st3 = rec_boot3.get_stats();
    std::printf("Summary: boot1_committed=%u snap_bytes=%zu boot2_was_frozen=%d "
                "boot3_recovered_frozen=%d boot3_reason=%u\n",
                st1.committed, snap_bytes, ar_frozen.was_frozen ? 1 : 0, rec_boot3.frozen() ? 1 : 0,
                static_cast<unsigned>(st3.freeze_cause));

    return (st1.committed == 5U && snap_bytes == sizeof g_retained_ram && ar_frozen.was_frozen &&
            !ar_reset.was_frozen && rec_boot3.frozen() &&
            st3.freeze_cause == clio::flight_recorder::trigger_reason::recovered)
               ? 0
               : 1;
}
