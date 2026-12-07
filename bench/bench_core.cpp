// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Host micro-benchmarks of the hot paths. Numbers are for the build machine only and say
// nothing about a target's cycle counts; use them to compare changes, not to size firmware.

#include "clio/buffer/ring.hpp"
#include "clio/core/wire.hpp"
#include "clio/log.hpp"
#include "clio/log/logger.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{
alignas(4) std::uint8_t g_mem[1U << 20U];
clio::buffer::mpsc_ring g_ring;
clio::log::logger g_log;
volatile std::uint32_t g_sink;

template <class F>
void run(const char* name, std::uint32_t iters, F&& f)
{
    // Warm up, then time; the ring is drained outside the timed region when needed.
    for (std::uint32_t i = 0; i < 1000; ++i)
    {
        f(i);
    }
    const auto t0 = std::chrono::steady_clock::now();
    for (std::uint32_t i = 0; i < iters; ++i)
    {
        f(i);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / iters;
    std::printf("%-44s %8.1f ns/op\n", name, ns);
}

void drain()
{
    for (auto v = g_ring.peek(); v.data != nullptr; v = g_ring.peek())
    {
        g_sink = g_sink + v.size;
        g_ring.pop();
    }
}
} // namespace

int main()
{
    (void)g_ring.init(g_mem, sizeof g_mem);
    (void)g_log.init(g_ring);
    clio::log::install(&g_log);
    static clio::log::filter flt;
    clio::log::install_filter(&flt);

    constexpr std::uint32_t n = 2'000'000;
    run("CLIO_INFO, no arguments", n,
        [](std::uint32_t i)
        {
            CLIO_INFO("tick");
            if ((i & 1023U) == 0U)
                drain();
        });
    run("CLIO_INFO, 3 integer arguments", n,
        [](std::uint32_t i)
        {
            CLIO_INFO("a={} b={} c={}", i, i * 3U, -static_cast<int>(i));
            if ((i & 1023U) == 0U)
                drain();
        });
    run("CLIO_INFO, string argument (16 chars)", n,
        [](std::uint32_t i)
        {
            CLIO_INFO("name={}", "sixteen-chars-xx");
            if ((i & 1023U) == 0U)
                drain();
        });
    flt.set_global(clio::level::error);
    run("CLIO_INFO filtered out at run time", n * 10U,
        [](std::uint32_t i) { CLIO_INFO("a={} b={} c={}", i, i * 3U, -static_cast<int>(i)); });
    flt.set_global(clio::level::trace);
    drain();
    run("ring reserve+commit+peek+pop, 32 bytes", n,
        [](std::uint32_t)
        {
            auto r = g_ring.reserve(32);
            std::memset(r.data, 0x5A, 32);
            (void)g_ring.commit(r);
            auto v = g_ring.peek();
            g_sink = g_sink + v.size;
            g_ring.pop();
        });
    static std::uint8_t rec[48];
    static std::uint8_t frame[64];
    std::memset(rec, 0x11, sizeof rec);
    run("frame_record (COBS + CRC32), 48-byte record", n,
        [](std::uint32_t i)
        {
            rec[0] = static_cast<std::uint8_t>(i);
            g_sink = g_sink + static_cast<std::uint32_t>(
                                  clio::wire::frame_record({rec, sizeof rec}, frame, sizeof frame));
        });
    std::printf("(sink %u)\n", static_cast<unsigned>(g_sink));
    return 0;
}
