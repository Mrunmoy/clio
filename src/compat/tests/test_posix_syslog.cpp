// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Runtime test of the explicit glibc interposition target: the program calls the real POSIX
// names declared by glibc's <syslog.h>; the records must reach a Clio memory sink with the
// mapped levels and the configured mask. If glibc's own syslog() ran instead, nothing would
// arrive and the test fails.

#include "clio/compat/posix_syslog.hpp"
#include "clio/compat/text_sites.hpp"
#include "clio/log/logger.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"

#include <gtest/gtest.h>

#include <cerrno>
#include <cstdarg>
#include <string>
#include <syslog.h>
#include <vector>

extern "C" void fortified_syslog(int pri, const char* text);
extern "C" void fortified_vsyslog(int pri, const char* text);
extern "C" int fortify_level();

using namespace clio;

namespace
{
struct got
{
    level lvl;
    std::uint16_t module;
    std::string text;
};

struct PosixSyslogTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[1 << 14]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    sinks::dispatcher disp;
    sinks::memory_sink ms;
    std::uint8_t store[1 << 13];

    void SetUp() override
    {
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring), status::ok);
        sinks::dispatcher_config dc;
        dc.emit_loss_records = false;
        ASSERT_EQ(disp.init(ring, dc), status::ok);
        ASSERT_EQ(ms.init(store, sizeof store), status::ok);
        ASSERT_EQ(disp.attach(ms), status::ok);
        compat::posix_syslog_reset();
        compat::posix_syslog_config c;
        c.logger = &lg;
        c.pid = [](void*) noexcept -> std::uint32_t { return 4321; };
        compat::posix_syslog_configure(c);
    }
    void TearDown() override
    {
        closelog();
        compat::posix_syslog_reset();
    }
    // Drains the ring into the memory sink and decodes the frames read back from it.
    std::vector<got> collect()
    {
        disp.drain(1000);
        std::vector<std::uint8_t> bytes(ms.bytes_available());
        bytes.resize(ms.read(bytes.data(), bytes.size()));
        std::vector<got> out;
        std::vector<std::uint8_t> frame;
        for (std::uint8_t b : bytes)
        {
            if (b != 0)
            {
                frame.push_back(b);
                continue;
            }
            std::uint8_t recbuf[512];
            status st = status::ok;
            const std::size_t n =
                wire::unframe_record({frame.data(), frame.size()}, recbuf, sizeof recbuf, st);
            frame.clear();
            EXPECT_GT(n, 0U);
            wire::parsed_record p{};
            EXPECT_EQ(wire::parse_record({recbuf, n}, p), status::ok);
            wire::reader r(p.args.data, p.args.size);
            wire::arg_value a{};
            EXPECT_EQ(wire::read_arg(r, a), status::ok);
            out.push_back({static_cast<level>(p.h.lvl), p.h.module,
                           std::string(reinterpret_cast<const char*>(a.b.data), a.b.size)});
        }
        return out;
    }
};

void call_vsyslog(int pri, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsyslog(pri, fmt, ap);
    va_end(ap);
}
} // namespace

TEST_F(PosixSyslogTest, PrioritiesMapToClioLevels)
{
    const int sev[8] = {LOG_EMERG,   LOG_ALERT,  LOG_CRIT, LOG_ERR,
                        LOG_WARNING, LOG_NOTICE, LOG_INFO, LOG_DEBUG};
    const level expect[8] = {level::emergency, level::alert,  level::critical, level::error,
                             level::warning,   level::notice, level::info,     level::debug};
    for (int i = 0; i < 8; ++i)
    {
        syslog(LOG_LOCAL2 | sev[i], "severity %d", sev[i]);
    }
    auto g = collect();
    ASSERT_EQ(g.size(), 8U);
    for (int i = 0; i < 8; ++i)
    {
        EXPECT_EQ(g[i].lvl, expect[i]) << i;
        EXPECT_EQ(g[i].module, module_id("syslog"));
        EXPECT_EQ(g[i].text, "severity " + std::to_string(sev[i]));
    }
}

TEST_F(PosixSyslogTest, OpenlogIdentPidAndVsyslog)
{
    openlog("myapp", LOG_PID, LOG_DAEMON);
    syslog(LOG_WARNING, "disk %s at %d%%", "sda", 91);
    call_vsyslog(LOG_ERR, "via vsyslog %u\n", 7U);
    closelog();
    syslog(LOG_INFO, "after close");
    openlog("other", 0, 0);
    syslog(LOG_INFO, "no pid");
    auto g = collect();
    ASSERT_EQ(g.size(), 4U);
    EXPECT_EQ(g[0].text, "myapp[4321]: disk sda at 91%");
    EXPECT_EQ(g[0].lvl, level::warning);
    EXPECT_EQ(g[1].text, "myapp[4321]: via vsyslog 7");
    EXPECT_EQ(g[1].lvl, level::error);
    EXPECT_EQ(g[2].text, "after close");
    EXPECT_EQ(g[3].text, "other: no pid");
}

TEST_F(PosixSyslogTest, SetlogmaskUptoAndMaskSemantics)
{
    EXPECT_EQ(setlogmask(LOG_UPTO(LOG_WARNING)), 0xFF);
    syslog(LOG_INFO, "masked info");
    syslog(LOG_DEBUG, "masked debug");
    syslog(LOG_WARNING, "kept warning");
    syslog(LOG_EMERG, "kept emerg");
    EXPECT_EQ(setlogmask(0), LOG_UPTO(LOG_WARNING)) << "0 queries without changing";
    EXPECT_EQ(setlogmask(LOG_MASK(LOG_DEBUG)), LOG_UPTO(LOG_WARNING));
    syslog(LOG_ERR, "masked err");
    syslog(LOG_DEBUG, "kept debug");
    auto g = collect();
    ASSERT_EQ(g.size(), 3U);
    EXPECT_EQ(g[0].text, "kept warning");
    EXPECT_EQ(g[1].text, "kept emerg");
    EXPECT_EQ(g[2].text, "kept debug");
    EXPECT_EQ(g[2].lvl, level::debug);
    EXPECT_EQ(compat::posix_syslog_statistics().masked, 3U);
}

TEST_F(PosixSyslogTest, PercentMUsesErrnoAndPreservesIt)
{
    errno = ENOENT;
    syslog(LOG_ERR, "open failed: %m (100%%)");
    EXPECT_EQ(errno, ENOENT);
    auto g = collect();
    ASSERT_EQ(g.size(), 1U);
    EXPECT_EQ(g[0].text, std::string("open failed: ") + std::strerror(ENOENT) + " (100%)");
}

TEST_F(PosixSyslogTest, FortifiedCallSitesAreInterposedToo)
{
    EXPECT_GT(fortify_level(), 0) << "the helper TU must be built with _FORTIFY_SOURCE";
    fortified_syslog(LOG_NOTICE, "a");
    fortified_vsyslog(LOG_CRIT, "b");
    auto g = collect();
    ASSERT_EQ(g.size(), 2U);
    EXPECT_EQ(g[0].text, "fortified a");
    EXPECT_EQ(g[0].lvl, level::notice);
    EXPECT_EQ(g[1].text, "fortified v b");
    EXPECT_EQ(g[1].lvl, level::critical);
}

TEST_F(PosixSyslogTest, LongMessagesAreBoundedAndNoLoggerCountsDropped)
{
    const std::string big(1000, 'z');
    syslog(LOG_INFO, "%s", big.c_str());
    auto g = collect();
    ASSERT_EQ(g.size(), 1U);
    EXPECT_LT(g[0].text.size(), static_cast<std::size_t>(CLIO_COMPAT_SYSLOG_LINE));
    compat::posix_syslog_configure({});
    ASSERT_EQ(log::installed(), nullptr);
    syslog(LOG_INFO, "nowhere");
    EXPECT_EQ(compat::posix_syslog_statistics().dropped, 1U);
}

TEST_F(PosixSyslogTest, LongFormatWithoutPercentMAndTruncatedPercentMAreSafe)
{
    // Long format without %m (whose %d sits at the CLIO_COMPAT_SYSLOG_LINE boundary) is passed
    // directly to vsnprintf without format truncation.
    const std::string long_fmt = std::string(CLIO_COMPAT_SYSLOG_LINE - 2, 'a') + "%d";
    syslog(LOG_INFO, long_fmt.c_str(), 42);

    // Format with %m whose trailing %08x would straddle the CLIO_COMPAT_SYSLOG_LINE boundary.
    errno = ENOENT;
    const std::string err_str = std::strerror(ENOENT);
    const std::size_t pad = CLIO_COMPAT_SYSLOG_LINE - err_str.size() - 3;
    const std::string straddle_fmt = "%m" + std::string(pad, 'x') + "%08x";
    syslog(LOG_ERR, straddle_fmt.c_str(), 0x1234U);

    // Format with %m and trailing incomplete specifier.
    const std::string incomplete_fmt = "%m %10";
    syslog(LOG_ERR, incomplete_fmt.c_str(), 0);

    auto g = collect();
    ASSERT_EQ(g.size(), 3U);
    EXPECT_GT(g[0].text.size(), 0U);
    EXPECT_LT(g[0].text.size(), static_cast<std::size_t>(CLIO_COMPAT_SYSLOG_LINE));
    EXPECT_EQ(g[0].text.find('%'), std::string::npos);
    EXPECT_EQ(g[1].text.substr(0, err_str.size()), err_str);
    EXPECT_EQ(g[1].text.find('%'), std::string::npos);
    EXPECT_EQ(g[2].text, err_str + " ");
}
