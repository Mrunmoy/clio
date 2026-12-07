// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/log.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/syslog/parser.hpp"
#include "clio/syslog/syslog_sink.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace clio;
using namespace clio::syslog;

namespace
{
struct capture
{
    std::vector<std::string> datagrams;
    std::string stream;
    std::size_t max_per_call = 1u << 30;
    sinks::stream_sink* target = nullptr;
    bool datagram = true;
    static std::size_t write(void* c, const std::uint8_t* d, std::size_t n) noexcept
    {
        auto* self = static_cast<capture*>(c);
        const std::size_t k = n < self->max_per_call ? n : self->max_per_call;
        if (self->datagram)
        {
            self->datagrams.emplace_back(reinterpret_cast<const char*>(d), n);
            return n;
        }
        self->stream.append(reinterpret_cast<const char*>(d), k);
        if (k < n && self->target != nullptr)
        {
            self->target->notify_writable();
        }
        return k;
    }
};

std::uint64_t g_now = 0;
std::uint64_t read_now(void*) noexcept
{
    return g_now;
}

struct SyslogSinkTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[8192]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    sinks::dispatcher disp;
    clock_domain domains[2] = {
        {1, clock_kind::realtime_unix, sync_state::synchronised, 64, 1000000000, 250000},
        {2, clock_kind::monotonic, sync_state::unknown, 64, 1000, 0}};
    clock_source rt{&read_now, nullptr, domains[0]};
    clock_source mono{&read_now, nullptr, domains[1]};
    capture cap;
    std::uint8_t staging[4096];
    char scratch[syslog_sink::scratch_size(2048)];
    syslog_sink sink;
    syslog_config cfg;

    void SetUp() override
    {
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring, &rt), status::ok);
        sinks::dispatcher_config dc;
        dc.emit_loss_records = false;
        ASSERT_EQ(disp.init(ring, dc), status::ok);
        cfg.hostname = "dev-01.example.com";
        cfg.app_name = "clio-test";
        cfg.procid = "42";
        cfg.fac = facility::local3;
        cfg.domains = domains;
        cfg.domain_count = 2;
        cfg.clio_sd_id = "clio@32473";
        log::install(&lg);
    }
    void TearDown() override
    {
        log::install(nullptr);
    }
    void start(transport_mode mode, std::size_t max = 0)
    {
        cfg.mode = mode;
        cfg.max_message = max;
        cap.datagram = mode == transport_mode::udp;
        cap.target = &sink;
        ASSERT_EQ(sink.init({&capture::write, nullptr, &cap}, staging, sizeof staging, scratch,
                            sizeof scratch, cfg),
                  status::ok);
        ASSERT_EQ(disp.attach(sink), status::ok);
    }
    std::vector<std::string> stream_messages()
    {
        std::vector<std::string> out;
        std::string_view rest = cap.stream;
        while (!rest.empty())
        {
            std::string_view msg;
            std::size_t used = 0;
            EXPECT_EQ(parse_octet_counted(rest, msg, used), status::ok);
            if (used == 0)
            {
                break;
            }
            out.emplace_back(msg);
            rest.remove_prefix(used);
        }
        return out;
    }
};
} // namespace

TEST_F(SyslogSinkTest, UdpMessageFieldsSurviveStrictParse)
{
    start(transport_mode::udp);
    g_now = 1065910455003000000ULL; // 2003-10-11T22:14:15.003Z in ns
    CLIO_LOG_M(storage, ERROR, "disk {} failed: \"{}\"", 3U, "io]");
    disp.drain(10);
    ASSERT_EQ(cap.datagrams.size(), 1U);
    const std::string& s = cap.datagrams[0];
    parsed_message m;
    ASSERT_EQ(parse(s, m), status::ok) << s;
    EXPECT_EQ(m.facility, 19);
    EXPECT_EQ(m.severity, 3); // ERROR -> 3 (section 6.2.1 table 2)
    EXPECT_EQ(m.timestamp, "2003-10-11T22:14:15.003000Z");
    EXPECT_EQ(m.hostname, "dev-01.example.com");
    EXPECT_EQ(m.app_name, "clio-test");
    EXPECT_EQ(m.procid, "42");
    EXPECT_EQ(m.msgid, "storage");
    EXPECT_EQ(m.msg, "disk 3 failed: \"io]\"");
    std::vector<std::string> params;
    ASSERT_EQ(for_each_sd_param(m.structured_data,
                                [&](std::string_view id, std::string_view n, std::string_view v) {
                                    params.push_back(std::string(id) + ":" + std::string(n) + "=" +
                                                     std::string(v));
                                }),
              status::ok);
    ASSERT_EQ(params.size(), 6U);
    EXPECT_EQ(params[0], "timeQuality:tzKnown=1");
    EXPECT_EQ(params[1], "timeQuality:isSynced=1");
    EXPECT_EQ(params[2], "timeQuality:syncAccuracy=250");
    EXPECT_EQ(params[3], "clio@32473:module=storage");
    EXPECT_EQ(params[5], "clio@32473:seq=0");
}

TEST_F(SyslogSinkTest, NonRealtimeClockGivesNilTimestamp)
{
    ASSERT_EQ(lg.init(ring, &mono), status::ok);
    start(transport_mode::udp);
    ASSERT_EQ(lg.emit_text(module_id("stdio"), level::info, 0, "hello\n"), status::ok);
    disp.drain(10);
    ASSERT_EQ(cap.datagrams.size(), 1U);
    parsed_message m;
    ASSERT_EQ(parse(cap.datagrams[0], m), status::ok);
    EXPECT_FALSE(m.ts.present) << "section 6.2.3: NILVALUE without system time";
    EXPECT_EQ(m.severity, 6);
    EXPECT_EQ(m.msg, "hello");
    EXPECT_TRUE(m.msgid.empty());
    EXPECT_EQ(m.structured_data.find("timeQuality"), std::string_view::npos);
}

TEST_F(SyslogSinkTest, UdpRespectsSizeLimitAndTruncatesAtEnd)
{
    start(transport_mode::udp, 250);
    CLIO_LOG_M(storage, WARNING, "{} {} {}",
               "0123456789012345678901234567890123456789012345678901234567890123",
               "0123456789012345678901234567890123456789012345678901234567890123", 7U);
    disp.drain(10);
    ASSERT_EQ(cap.datagrams.size(), 1U);
    EXPECT_EQ(cap.datagrams[0].size(), 250U);
    parsed_message m;
    EXPECT_EQ(parse(cap.datagrams[0], m), status::ok);
    EXPECT_EQ(sink.stats().accepted, 1U);
    EXPECT_EQ(m.msg.substr(0, 10), "0123456789");

    // A limit too small for HEADER and STRUCTURED-DATA is a failure, not a silent cut.
    syslog_sink tiny;
    cfg.max_message = 100;
    char small_scratch[syslog_sink::scratch_size(100)];
    std::uint8_t small_staging[512];
    ASSERT_EQ(tiny.init({&capture::write, nullptr, &cap}, small_staging, sizeof small_staging,
                        small_scratch, sizeof small_scratch, cfg),
              status::ok);
    ASSERT_EQ(disp.attach(tiny), status::ok);
    CLIO_LOG_M(storage, WARNING, "x");
    disp.drain(10);
    EXPECT_EQ(tiny.stats().failed, 1U);
}

TEST_F(SyslogSinkTest, TcpOctetCountedFramesSurvivePartialWrites)
{
    start(transport_mode::tcp_octet_counted);
    cap.max_per_call = 7;
    for (unsigned i = 0; i < 30; ++i)
    {
        CLIO_LOG_M(storage, INFO, "message number {}", i);
    }
    disp.drain(100);
    EXPECT_EQ(disp.flush(), status::ok);
    auto msgs = stream_messages();
    ASSERT_EQ(msgs.size(), 30U);
    for (unsigned i = 0; i < 30; ++i)
    {
        parsed_message m;
        ASSERT_EQ(parse(msgs[i], m), status::ok);
        EXPECT_EQ(m.msg, "message number " + std::to_string(i));
    }
}

TEST_F(SyslogSinkTest, RateLimiterDropsExcess)
{
    clock_source frozen{&read_now, nullptr, domains[1]};
    token_bucket tb;
    ASSERT_EQ(tb.init(&frozen, 1, 3), status::ok);
    cfg.limiter = &tb;
    start(transport_mode::udp);
    for (unsigned i = 0; i < 10; ++i)
    {
        CLIO_LOG_M(storage, INFO, "n {}", i);
    }
    disp.drain(100);
    EXPECT_EQ(cap.datagrams.size(), 3U);
    EXPECT_EQ(sink.rate_limited(), 7U);
    EXPECT_EQ(sink.stats().dropped, 7U);
}

TEST_F(SyslogSinkTest, InitValidatesConfiguration)
{
    syslog_sink s2;
    syslog_config bad = cfg;
    bad.hostname = "bad host";
    EXPECT_EQ(s2.init({&capture::write, nullptr, &cap}, staging, sizeof staging, scratch,
                      sizeof scratch, bad),
              status::invalid_argument);
    bad = cfg;
    bad.clio_sd_id = "clio";
    EXPECT_EQ(s2.init({&capture::write, nullptr, &cap}, staging, sizeof staging, scratch,
                      sizeof scratch, bad),
              status::invalid_argument);
    EXPECT_EQ(s2.init({&capture::write, nullptr, &cap}, staging, sizeof staging, scratch, 10, cfg),
              status::invalid_argument);
}
