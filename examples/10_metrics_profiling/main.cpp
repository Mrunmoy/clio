// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 10: Bounded metrics (counter, gauge, high-water, histogram) and instrumentation
// profiling (`CLIO_PROFILE_SCOPE`) with inclusive/exclusive attribution and record export.

#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/metrics/export.hpp"
#include "clio/metrics/registry.hpp"
#include "clio/profile.hpp"
#include "clio/profile/export.hpp"
#include "clio/profile/host_clock.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"

#include <cstdint>
#include <cstdio>

namespace
{

alignas(8) std::uint8_t g_ring_mem[8192];
clio::metrics::metric_slot g_metric_slots[8];
clio::metrics::histogram_storage<4> g_latency_buckets;
clio::profile::scope_entry g_profile_table[8];
clio::profile::frame g_profile_stack[8];

volatile std::uint64_t g_work_sink = 0;

void inner_dsp_step(std::uint32_t iterations) noexcept
{
    CLIO_PROFILE_SCOPE("inner_dsp_step");
    std::uint64_t acc = 0;
    for (std::uint32_t i = 0; i < iterations; ++i)
    {
        acc += (i * 31U) ^ 0x5AU;
    }
    g_work_sink = acc;
}

void outer_frame_step(std::uint32_t iterations) noexcept
{
    CLIO_PROFILE_SCOPE("outer_frame_step");
    inner_dsp_step(iterations);
    inner_dsp_step(iterations / 2U);
}

} // namespace

int main()
{
    clio::buffer::mpsc_ring ring;
    if (!clio::ok(ring.init(g_ring_mem, sizeof g_ring_mem)))
    {
        return 1;
    }

    const clio::clock_source clock = clio::profile::host::steady_clock_source(0U);
    clio::log::logger logger;
    if (!clio::ok(logger.init(ring, &clock)))
    {
        return 1;
    }
    clio::log::install(&logger);

    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring)))
    {
        return 1;
    }
    clio::sinks::null_sink sink;
    if (!clio::ok(dispatch.attach(sink)))
    {
        return 1;
    }

    // 1. Bounded metrics registry over caller-owned slots.
    clio::metrics::registry reg;
    if (!clio::ok(reg.init(g_metric_slots, 8U)))
    {
        return 1;
    }

    static constexpr std::int64_t k_bounds[4] = {10, 50, 200, 1000};

    clio::metrics::metric_descriptor d_frames{};
    d_frames.name = "daq_frames_total";
    d_frames.unit = "frames";
    d_frames.type = clio::metrics::metric_type::counter;

    clio::metrics::metric_descriptor d_temp{};
    d_temp.name = "board_temp_mc";
    d_temp.unit = "mC";
    d_temp.type = clio::metrics::metric_type::gauge;

    clio::metrics::metric_descriptor d_depth{};
    d_depth.name = "queue_high_water";
    d_depth.unit = "items";
    d_depth.type = clio::metrics::metric_type::high_water;

    clio::metrics::metric_descriptor d_lat{};
    d_lat.name = "dsp_latency_us";
    d_lat.unit = "us";
    d_lat.type = clio::metrics::metric_type::histogram;
    d_lat.bounds = k_bounds;
    d_lat.bound_count = 4U;

    clio::metrics::counter m_frames;
    clio::metrics::gauge m_temp;
    clio::metrics::high_water m_depth;
    clio::metrics::histogram m_lat;

    if (!clio::ok(reg.add(d_frames, m_frames)) || !clio::ok(reg.add(d_temp, m_temp)) ||
        !clio::ok(reg.add(d_depth, m_depth)) ||
        !clio::ok(reg.add(d_lat, m_lat, g_latency_buckets.buckets, 5U)))
    {
        return 1;
    }

    // 2. Instrumentation profiler over caller-owned table and stack.
    clio::profile::profiler prof;
    if (!clio::ok(prof.init(g_profile_table, 8U, g_profile_stack, 8U, &clock)))
    {
        return 1;
    }
    clio::profile::install(&prof);
    clio::profile::set_enabled(true);

    // Run simulated workload updating metrics and profiling scopes.
    const std::int64_t lat_samples[5] = {8, 32, 120, 450, 1500};
    for (std::uint32_t i = 0; i < 5U; ++i)
    {
        outer_frame_step(2000U);
        m_frames.inc();
        m_temp.set(25000 + static_cast<std::int64_t>(i * 150U));
        m_depth.record(static_cast<std::int64_t>((i == 2U) ? 14U : (i + 3U)));
        m_lat.record(lat_samples[i]);
    }

    // Export both metrics and profile snapshots as Clio binary records.
    const clio::metrics::export_result m_exp = clio::metrics::export_all(logger, reg);
    const clio::profile::export_result p_exp = clio::profile::export_all(logger, prof);

    while (dispatch.drain(32U) != 0U)
    {
    }
    if (!clio::ok(dispatch.flush()))
    {
        return 1;
    }

    // Verify snapshots directly.
    clio::metrics::metric_snapshot s_frames{};
    clio::metrics::metric_snapshot s_depth{};
    clio::metrics::metric_snapshot s_lat{};
    if (!clio::ok(reg.snapshot(0U, s_frames)) || !clio::ok(reg.snapshot(2U, s_depth)) ||
        !clio::ok(reg.snapshot(3U, s_lat)))
    {
        return 1;
    }

    std::uint32_t scopes_seen = 0U;
    for (std::size_t i = 0; i < prof.capacity(); ++i)
    {
        clio::profile::scope_entry e{};
        if (clio::ok(prof.read(i, e)))
        {
            ++scopes_seen;
            std::printf("Profile scope %-18s calls=%llu incl_ns=%llu excl_ns=%llu max_ns=%llu\n",
                        e.name != nullptr ? e.name : "<unnamed>",
                        static_cast<unsigned long long>(e.calls),
                        static_cast<unsigned long long>(e.inclusive),
                        static_cast<unsigned long long>(e.exclusive),
                        static_cast<unsigned long long>(e.max_inclusive));
        }
    }

    std::printf("Summary: frames=%lld high_water=%lld hist_count=%llu exported(metrics=%u "
                "profiles=%u)\n",
                static_cast<long long>(s_frames.value), static_cast<long long>(s_depth.value),
                static_cast<unsigned long long>(s_lat.count), m_exp.exported, p_exp.exported);

    clio::profile::install(nullptr);
    clio::log::install(nullptr);
    return (s_frames.value == 5 && s_depth.value == 14 && s_lat.count == 5U &&
            m_exp.exported == 4U && m_exp.failed == 0U && p_exp.exported == 2U &&
            p_exp.failed == 0U && scopes_seen == 2U)
               ? 0
               : 1;
}
