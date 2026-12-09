// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 16: Independent consumer built out-of-tree against an installed Clio package via
// `find_package(clio REQUIRED)`.

#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/metrics/registry.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"

#include <cstdint>
#include <cstdio>

namespace
{

alignas(8) std::uint8_t g_ring_mem[2048];
clio::metrics::metric_slot g_slots[2];

} // namespace

int main()
{
    clio::buffer::mpsc_ring ring;
    if (!clio::ok(ring.init(g_ring_mem, sizeof g_ring_mem)))
    {
        return 1;
    }

    clio::log::logger logger;
    if (!clio::ok(logger.init(ring)))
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

    clio::metrics::registry reg;
    if (!clio::ok(reg.init(g_slots, 2U)))
    {
        return 1;
    }
    clio::metrics::metric_descriptor desc{};
    desc.name = "consumer_requests";
    desc.type = clio::metrics::metric_type::counter;
    clio::metrics::counter reqs;
    if (!clio::ok(reg.add(desc, reqs)))
    {
        return 1;
    }

    reqs.add(3U);
    CLIO_INFO("Installed Clio package consumer verified (requests={})", 3U);

    while (dispatch.drain(16U) != 0U)
    {
    }
    if (!clio::ok(dispatch.flush()))
    {
        return 1;
    }

    clio::metrics::metric_snapshot snap{};
    if (!clio::ok(reg.snapshot(0U, snap)))
    {
        return 1;
    }

    std::printf("Installed consumer OK: emitted=%u delivered=%u metric=%lld\n",
                static_cast<unsigned>(logger.stats().emitted), dispatch.stats().delivered,
                static_cast<long long>(snap.value));

    clio::log::install(nullptr);
    return (logger.stats().emitted == 1U && dispatch.stats().delivered == 1U && snap.value == 3)
               ? 0
               : 1;
}
