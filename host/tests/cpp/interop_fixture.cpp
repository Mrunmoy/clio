// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Host-tool interop fixture: logs through the real Clio logger and writes a CLIOCAP1 capture
// framed by the device-side wire::frame_record. Built by host/tests/test_cpp_interop.py.

#define CLIO_MODULE_NAME storage
#include "clio/core/wire.hpp"
#include "clio/log.hpp"

#include <cstdio>

namespace
{
std::uint64_t g_ticks = 1000;
std::uint64_t read_clock(void*) noexcept
{
    g_ticks += 250;
    return g_ticks;
}
std::uint32_t context_id(void*) noexcept
{
    return 7;
}
std::uint8_t core_id(void*) noexcept
{
    return 1;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        return 2;
    }
    alignas(8) static std::uint8_t mem[1U << 16U];
    clio::buffer::mpsc_ring ring;
    if (ring.init(mem, sizeof mem) != clio::status::ok)
    {
        return 3;
    }
    clio::clock_source clk;
    clk.read = read_clock;
    clk.domain.id = 0;
    clk.domain.frequency_hz = 1000000;
    clio::context_source ctx;
    ctx.context_id = context_id;
    ctx.core_id = core_id;
    clio::log::logger lg;
    if (lg.init(ring, &clk, &ctx) != clio::status::ok)
    {
        return 4;
    }
    clio::log::install(&lg);
    clio::log::filter flt;
    clio::log::install_filter(&flt);

    unsigned size = 512;
    int block = -3;
    CLIO_INFO("link up speed={} duplex={}", 100U, "full");
    CLIO_WARNING("temp {} delta {} ok {}", 1.5F, -2, true);
    CLIO_ERROR("ptr {} ch {} big {} neg {}", reinterpret_cast<void*>(0x1234), 'x',
               18446744073709551615ULL, -9223372036854775807LL - 1);
    CLIO_EVENT(storage_write_started, size, block);
    CLIO_INFO("dbl {} str {}", 2.25,
              "a string that is definitely longer than sixty-four characters, "
              "so the logger must cut it and set the truncated flag");
    CLIO_INFO("braces {{}} literal and {}", 7U);
    CLIO_INFO("no args");

    std::FILE* f = std::fopen(argv[1], "wb");
    if (f == nullptr)
    {
        return 5;
    }
    std::fwrite("CLIOCAP1", 1, 8, f);
    for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
    {
        std::uint8_t out[1024];
        const std::size_t n = clio::wire::frame_record({v.data, v.size}, out, sizeof out);
        if (n == 0)
        {
            return 6;
        }
        std::fwrite(out, 1, n, f);
        ring.pop();
    }
    std::fclose(f);
    return 0;
}
