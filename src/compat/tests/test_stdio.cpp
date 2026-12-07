// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Host tests of the stdio bridge. glibc has no _write hook, so the hook body (stdio_write, which
// newlib's _write and picolibc's stdout put function call) is exercised directly.

#include "clio/compat/stdio.hpp"
#include "clio/compat/text_sites.hpp"
#include "clio/log/logger.hpp"
#include "clio/sinks/dictionary.hpp"

#include <gtest/gtest.h>

#include <cerrno>
#include <string>
#include <thread>
#include <vector>

using namespace clio;
using namespace clio::compat;

namespace
{
struct rec
{
    level lvl;
    std::uint16_t module;
    std::uint32_t event;
    std::string text;
};

struct StdioTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[1 << 16]{};
    buffer::mpsc_ring ring;
    log::logger lg;

    void SetUp() override
    {
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring), status::ok);
        stdio_reset();
        stdio_config c;
        c.logger = &lg;
        stdio_configure(c);
    }
    void TearDown() override
    {
        stdio_reset();
        stdio_configure({});
    }
    std::vector<rec> take()
    {
        std::vector<rec> out;
        for (auto v = ring.peek(); v.data != nullptr; v = ring.peek())
        {
            wire::parsed_record p{};
            EXPECT_EQ(wire::parse_record({v.data, v.size}, p), status::ok);
            EXPECT_EQ(p.h.k, wire::kind::text);
            wire::reader r(p.args.data, p.args.size);
            wire::arg_value a{};
            EXPECT_EQ(wire::read_arg(r, a), status::ok);
            out.push_back({static_cast<level>(p.h.lvl), p.h.module, p.h.event_id,
                           std::string(reinterpret_cast<const char*>(a.b.data), a.b.size)});
            ring.pop();
        }
        return out;
    }
};

int w(int fd, const std::string& s)
{
    return stdio_write(fd, s.data(), static_cast<int>(s.size()));
}
} // namespace

TEST_F(StdioTest, AssemblesLinesPerStreamWithLevels)
{
    EXPECT_EQ(w(1, "hello "), 6);
    EXPECT_EQ(w(2, "bad"), 3);
    EXPECT_EQ(w(1, "world\nsecond"), 12);
    EXPECT_EQ(w(2, " thing\n"), 7);
    auto r = take();
    ASSERT_EQ(r.size(), 2U);
    EXPECT_EQ(r[0].text, "hello world");
    EXPECT_EQ(r[0].lvl, level::info);
    EXPECT_EQ(r[0].module, module_id("stdio"));
    EXPECT_EQ(r[0].event, text_event_id<"stdio">(level::info));
    EXPECT_EQ(r[1].text, "bad thing");
    EXPECT_EQ(r[1].lvl, level::error);
    stdio_flush();
    r = take();
    ASSERT_EQ(r.size(), 1U);
    EXPECT_EQ(r[0].text, "second");
}

TEST_F(StdioTest, DictionaryResolvesStdioModule)
{
    sinks::dict_entry e{};
    ASSERT_EQ(sinks::dictionary::linked().find(text_event_id<"stdio">(level::error), e),
              status::ok);
    EXPECT_EQ(e.module_name, "stdio");
    EXPECT_EQ(e.k, wire::kind::text);
    EXPECT_EQ(e.signature, "s");
}

TEST_F(StdioTest, LongLinesAreCutNotLost)
{
    const std::string longline(CLIO_COMPAT_STDIO_LINE * 2 + 10, 'x');
    EXPECT_EQ(w(1, longline + "\n"), static_cast<int>(longline.size() + 1));
    auto r = take();
    ASSERT_EQ(r.size(), 3U);
    EXPECT_EQ(r[0].text.size() + r[1].text.size() + r[2].text.size(), longline.size());
}

TEST_F(StdioTest, OtherDescriptorsAndBadArguments)
{
    errno = 0;
    EXPECT_EQ(w(5, "x"), -1);
    EXPECT_EQ(errno, EBADF);
    errno = 0;
    EXPECT_EQ(stdio_write(1, nullptr, 3), -1);
    EXPECT_EQ(errno, EINVAL);
    EXPECT_EQ(stdio_write(1, "x", 0), 0);
    stdio_config c;
    c.logger = &lg;
    c.other_fd = [](void*, int fd, const char*, int len) noexcept { return fd == 3 ? len : -1; };
    stdio_configure(c);
    EXPECT_EQ(w(3, "file data"), 9);
    EXPECT_TRUE(take().empty());
}

TEST_F(StdioTest, NoLoggerModes)
{
    stdio_config c; // no logger, nothing installed
    ASSERT_EQ(log::installed(), nullptr);
    stdio_configure(c);
    EXPECT_EQ(w(1, "dropped\n"), 8) << "discard_and_succeed";
    c.mode = stdio_mode::report_error;
    stdio_configure(c);
    errno = 0;
    EXPECT_EQ(w(1, "dropped\n"), -1);
    EXPECT_EQ(errno, EIO);
    EXPECT_EQ(stdio_statistics().discarded, 16U);

    // With a raw console there is an output, so the bytes go there.
    static std::string raw;
    raw.clear();
    c.raw_write = [](void*, int, const char* b, int n) noexcept
    {
        raw.append(b, static_cast<std::size_t>(n));
        return n;
    };
    stdio_configure(c);
    EXPECT_EQ(w(2, "to console\n"), 11);
    EXPECT_EQ(raw, "to console\n");
}

TEST_F(StdioTest, BypassScopeKeepsSinkOutputOutOfTheLog)
{
    static std::string raw;
    raw.clear();
    stdio_config c;
    c.logger = &lg;
    c.raw_write = [](void*, int, const char* b, int n) noexcept
    {
        raw.append(b, static_cast<std::size_t>(n));
        return n;
    };
    stdio_configure(c);
    {
        stdio_bypass guard;
        EXPECT_EQ(w(1, "sink output\n"), 12);
        {
            stdio_bypass nested;
            EXPECT_EQ(w(1, "nested\n"), 7);
        }
    }
    EXPECT_EQ(raw, "sink output\nnested\n");
    EXPECT_TRUE(take().empty());
    EXPECT_EQ(w(1, "logged\n"), 7);
    EXPECT_EQ(take().size(), 1U);
}

TEST_F(StdioTest, ConcurrentWritersNeverBlockOrLoseBytes)
{
    constexpr int k_threads = 4;
    constexpr int k_lines = 400;
    std::vector<std::thread> ts;
    for (int t = 0; t < k_threads; ++t)
    {
        ts.emplace_back(
            [t]
            {
                for (int i = 0; i < k_lines; ++i)
                {
                    const std::string s =
                        "t" + std::to_string(t) + " line " + std::to_string(i) + "\n";
                    EXPECT_EQ(w(1, s), static_cast<int>(s.size()));
                }
            });
    }
    std::size_t bytes = 0;
    for (auto& th : ts)
    {
        th.join();
    }
    stdio_flush();
    for (const auto& r : take())
    {
        bytes += r.text.size();
    }
    std::size_t expected = 0;
    for (int t = 0; t < k_threads; ++t)
    {
        for (int i = 0; i < k_lines; ++i)
        {
            expected += ("t" + std::to_string(t) + " line " + std::to_string(i)).size();
        }
    }
    // Every byte except the newlines arrives, whether assembled or as a fragment.
    EXPECT_EQ(bytes, expected);
    EXPECT_EQ(lg.stats().dropped, 0U);
    RecordProperty("fragments", std::to_string(stdio_statistics().fragments));
}

TEST_F(StdioTest, ReentrantWriteDoesNotRecurseInfinitely)
{
    static int reentries = 0;
    static std::string raw;
    reentries = 0;
    raw.clear();

    clock_source clk{[](void*) noexcept -> std::uint64_t
                     {
                         if (reentries < 2)
                         {
                             ++reentries;
                             (void)stdio_write(1, "nested1\n", 8);
                             (void)stdio_write(2, "nested2\n", 8);
                         }
                         return 1;
                     },
                     nullptr,
                     clock_domain{1, clock_kind::monotonic, sync_state::unknown, 64, 0, 0}};
    log::logger re_lg;
    ASSERT_EQ(re_lg.init(ring, &clk), status::ok);
    stdio_config c;
    c.logger = &re_lg;
    c.raw_write = [](void*, int, const char* b, int n) noexcept
    {
        raw.append(b, static_cast<std::size_t>(n));
        return n;
    };
    stdio_configure(c);

    EXPECT_EQ(w(1, "outer\n"), 6);
    auto r = take();
    ASSERT_EQ(r.size(), 1U);
    EXPECT_EQ(r[0].text, "outer");
    EXPECT_EQ(raw, "nested1\nnested2\n");
    EXPECT_EQ(stdio_bypass_write(nullptr, "", 0), status::ok);
}

TEST_F(StdioTest, DefaultStderrFdFlushesAtErrorLevel)
{
    // Reset and use installed logger without calling stdio_configure() with custom config.
    stdio_reset();
    log::install(&lg);
    EXPECT_EQ(w(2, "partial err"), 11);
    stdio_flush();
    log::install(nullptr);
    auto r = take();
    ASSERT_EQ(r.size(), 1U);
    EXPECT_EQ(r[0].lvl, level::error);
    EXPECT_EQ(r[0].text, "partial err");
}
