// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/compat/iostream.hpp"
#include "clio/compat/text_sites.hpp"
#include "clio/log/logger.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/text_sink.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace clio;
using namespace clio::compat;

namespace
{
struct IostreamTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[1 << 14]{};
    buffer::mpsc_ring ring;
    log::logger lg;

    void SetUp() override
    {
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring), status::ok);
    }
    std::vector<std::pair<level, std::string>> take()
    {
        std::vector<std::pair<level, std::string>> out;
        for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
        {
            wire::parsed_record p{};
            EXPECT_EQ(wire::parse_record({v.data, v.size}, p), status::ok);
            EXPECT_EQ(p.h.module, module_id("iostream"));
            EXPECT_EQ(p.h.event_id, text_event_id<"iostream">(static_cast<level>(p.h.lvl)));
            wire::reader r(p.args.data, p.args.size);
            wire::arg_value a{};
            EXPECT_EQ(wire::read_arg(r, a), status::ok);
            out.emplace_back(static_cast<level>(p.h.lvl),
                             std::string(reinterpret_cast<const char*>(a.b.data), a.b.size));
            ring.pop();
        }
        return out;
    }
};
} // namespace

TEST_F(IostreamTest, RedirectedCoutEmitsLinesAndRestores)
{
    std::streambuf* original = std::cout.rdbuf();
    char buf[64];
    log_streambuf sb(buf, sizeof buf, level::notice, &lg);
    {
        stream_redirect r(std::cout, sb);
        EXPECT_EQ(r.previous(), original);
        std::cout << "value " << 42 << ' ' << 1.5 << std::endl;
        std::cout << "partial" << std::flush; // flush does not cut the line
        EXPECT_EQ(take().size(), 1U);
        std::cout << " done\n";
    }
    EXPECT_EQ(std::cout.rdbuf(), original);
    auto r = take();
    ASSERT_EQ(r.size(), 1U);
    EXPECT_EQ(r[0].first, level::notice);
    EXPECT_EQ(r[0].second, "partial done");
}

TEST_F(IostreamTest, UnitbufCerrDoesNotFragmentLines)
{
    char buf[64];
    log_streambuf sb(buf, sizeof buf, level::error, &lg);
    stream_redirect r(std::cerr, sb);
    ASSERT_TRUE(std::cerr.flags() & std::ios::unitbuf);
    std::cerr << "error " << 7 << " of " << 9 << '\n';
    auto got = take();
    ASSERT_EQ(got.size(), 1U);
    EXPECT_EQ(got[0].second, "error 7 of 9");
    EXPECT_EQ(got[0].first, level::error);
}

TEST_F(IostreamTest, PartialLineEmittedOnDestructionAndLongLinesCut)
{
    {
        char buf[8];
        log_streambuf sb(buf, sizeof buf, level::info, &lg);
        std::ostream os(&sb);
        os << "0123456789abcdef!" << "tail";
    }
    auto got = take();
    ASSERT_EQ(got.size(), 3U);
    EXPECT_EQ(got[0].second, "01234567");
    EXPECT_EQ(got[1].second, "89abcdef");
    EXPECT_EQ(got[2].second, "!tail");
}

TEST_F(IostreamTest, ClogWithoutBufferEmitsPerWrite)
{
    log_streambuf sb(nullptr, 0, level::debug, &lg);
    stream_redirect r(std::clog, sb);
    std::clog << "one\n";
    std::clog.write("two\n", 4);
    auto got = take();
    ASSERT_EQ(got.size(), 2U);
    EXPECT_EQ(got[1].second, "two");
}

namespace
{
log::logger* g_death_logger = nullptr;
[[noreturn]] void drain_then_abort()
{
    // Runs after the Clio hook: print what reached the ring, then abort.
    buffer::mpsc_ring* ring = g_death_logger->ring();
    sinks::dispatcher d;
    char line[128];
    sinks::text_sink ts;
    sinks::format_options o;
    o.timestamp = false;
    if (d.init(*ring) == status::ok &&
        ts.init({[](void*, const char* t, std::size_t n) noexcept
                 {
                     (void)!::write(2, t, n);
                     return status::ok;
                 },
                 nullptr},
                line, sizeof line, nullptr, o) == status::ok &&
        d.attach(ts) == status::ok)
    {
        d.drain(16);
    }
    std::abort();
}
} // namespace

TEST_F(IostreamTest, TerminateHookRecordsBeforeChaining)
{
    // "threadsafe" re-executes the test binary, which fails under user-mode emulation
    // (qemu-aarch64: the host kernel cannot exec the target binary). "fast" only forks.
    GTEST_FLAG_SET(death_test_style, std::getenv("CLIO_EMULATED") ? "fast" : "threadsafe");
    EXPECT_DEATH(
        {
            g_death_logger = &lg;
            std::set_terminate(&drain_then_abort);
            install_terminate_hook(&lg);
            std::terminate();
        },
        "CRITICAL iostream: std::terminate called");
}

TEST_F(IostreamTest, ReentrantWriteDoesNotRecurseInfinitely)
{
    static std::ostream* os_ptr = nullptr;
    static int reentries = 0;
    reentries = 0;

    clock_source clk{[](void*) noexcept -> std::uint64_t
                     {
                         if (reentries < 2 && os_ptr != nullptr)
                         {
                             ++reentries;
                             os_ptr->write("reentrant\n", 10);
                         }
                         return 1;
                     },
                     nullptr,
                     clock_domain{1, clock_kind::monotonic, sync_state::unknown, 64, 0, 0}};
    log::logger re_lg;
    ASSERT_EQ(re_lg.init(ring, &clk), status::ok);
    char buf[64];
    log_streambuf sb(buf, sizeof buf, level::info, &re_lg);
    std::ostream os(&sb);
    os_ptr = &os;
    os << "outer\n";
    os_ptr = nullptr;

    auto got = take();
    ASSERT_EQ(got.size(), 1U);
    EXPECT_EQ(got[0].second, "outer");
    EXPECT_GE(sb.dropped(), 1U);
}
