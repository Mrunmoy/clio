// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Formatter conformance. Section numbers refer to RFC 5424 unless stated otherwise.

#include "clio/syslog/parser.hpp"
#include "clio/syslog/rfc5424.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <ctime>
#include <random>
#include <string>

using namespace clio;
using namespace clio::syslog;

namespace
{
std::string fmt(const message& m, std::size_t cap = 1024, status* st = nullptr)
{
    std::string buf(cap, '\0');
    std::size_t len = 0;
    const status s = format(m, buf.data(), cap, len);
    if (st != nullptr)
    {
        *st = s;
    }
    buf.resize(len);
    return buf;
}

timestamp ts_of(std::int64_t secs, std::uint32_t us, std::uint8_t digits, std::int16_t off = 0)
{
    timestamp t;
    t.present = true;
    t.unix_seconds = secs;
    t.microseconds = us;
    t.frac_digits = digits;
    t.offset_minutes = off;
    return t;
}

const std::string bom = "\xEF\xBB\xBF";
} // namespace

TEST(Rfc5424Format, PriIsFacilityTimesEightPlusSeverity)
{
    // Section 6.2.1: kern/emergency is <0>, local4/notice is <165>.
    EXPECT_EQ(pri(facility::kern, 0), 0);
    EXPECT_EQ(pri(facility::local4, 5), 165);
    EXPECT_EQ(pri(facility::local7, 7), 191);
    message m;
    m.fac = facility::kern;
    m.severity = 0;
    EXPECT_EQ(fmt(m), "<0>1 - - - - - -");
}

TEST(Rfc5424Format, Section65Example1)
{
    // 2003-10-11T22:14:15.003Z
    message m;
    m.fac = facility::auth;
    m.severity = 2;
    m.ts = ts_of(1065910455, 3000, 3);
    m.hostname = "mymachine.example.com";
    m.app_name = "su";
    m.msgid = "ID47";
    m.msg = "'su root' failed for lonvick on /dev/pts/8";
    m.msg_utf8 = true;
    EXPECT_EQ(fmt(m), "<34>1 2003-10-11T22:14:15.003Z mymachine.example.com su - ID47 - " + bom +
                          "'su root' failed for lonvick on /dev/pts/8");
}

TEST(Rfc5424Format, Section65Example2WithOffset)
{
    // 2003-08-24T05:14:15.000003-07:00 == 12:14:15.000003Z
    message m;
    m.fac = facility::local4;
    m.severity = 5;
    m.ts = ts_of(1061727255, 3, 6, -7 * 60);
    m.hostname = "192.0.2.1";
    m.app_name = "myproc";
    m.procid = "8710";
    m.msg = "%% It's time to make the do-nuts.";
    EXPECT_EQ(fmt(m), "<165>1 2003-08-24T05:14:15.000003-07:00 192.0.2.1 myproc 8710 - - "
                      "%% It's time to make the do-nuts.");
}

TEST(Rfc5424Format, Section65Examples3And4StructuredData)
{
    const sd_param p1[] = {{"iut", "3"}, {"eventSource", "Application"}, {"eventID", "1011"}};
    const sd_param p2[] = {{"class", "high"}};
    const sd_element sd[] = {{"exampleSDID@32473", p1, 3}, {"examplePriority@32473", p2, 1}};
    message m;
    m.fac = facility::local4;
    m.severity = 5;
    m.ts = ts_of(1065910455, 3000, 3);
    m.hostname = "mymachine.example.com";
    m.app_name = "evntslog";
    m.msgid = "ID47";
    m.sd = sd;
    m.sd_count = 1;
    m.msg = "An application event log entry...";
    m.msg_utf8 = true;
    EXPECT_EQ(fmt(m),
              "<165>1 2003-10-11T22:14:15.003Z mymachine.example.com evntslog - ID47 "
              "[exampleSDID@32473 iut=\"3\" eventSource=\"Application\" eventID=\"1011\"] " +
                  bom + "An application event log entry...");
    m.sd_count = 2;
    m.msg = {};
    m.msg_utf8 = false;
    // Example 4: SD only, no MSG; elements follow each other without SP (section 6.3.5).
    EXPECT_EQ(fmt(m), "<165>1 2003-10-11T22:14:15.003Z mymachine.example.com evntslog - ID47 "
                      "[exampleSDID@32473 iut=\"3\" eventSource=\"Application\" eventID=\"1011\"]"
                      "[examplePriority@32473 class=\"high\"]");
}

TEST(Rfc5424Format, ParamValueEscapingRoundTrips)
{
    // Section 6.3.3: '"', '\' and ']' MUST be escaped; other characters are kept.
    const sd_param p[] = {{"v", "a\"b\\c]d\\x [e"}};
    const sd_element sd[] = {{"x@32473", p, 1}};
    message m;
    m.sd = sd;
    m.sd_count = 1;
    const std::string s = fmt(m);
    EXPECT_EQ(s, "<14>1 - - - - - [x@32473 v=\"a\\\"b\\\\c\\]d\\\\x [e\"]");
    parsed_message pm;
    ASSERT_EQ(parse(s, pm), status::ok);
    int params = 0;
    ASSERT_EQ(
        for_each_sd_param(pm.structured_data,
                          [&](std::string_view id, std::string_view name, std::string_view raw)
                          {
                              EXPECT_EQ(id, "x@32473");
                              EXPECT_EQ(name, "v");
                              char out[64];
                              std::size_t n = 0;
                              EXPECT_EQ(unescape_param_value(raw, out, sizeof out, n), status::ok);
                              EXPECT_EQ(std::string(out, n), "a\"b\\c]d\\x [e");
                              ++params;
                          }),
        status::ok);
    EXPECT_EQ(params, 1);
}

TEST(Rfc5424Format, RejectsFieldsViolatingTheAbnf)
{
    message m;
    status st = status::ok;
    m.hostname = "has space";
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "HOSTNAME is PRINTUSASCII (section 6)";
    m.hostname = {};
    const std::string app49(49, 'a');
    m.app_name = app49;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "APP-NAME 1*48";
    m.app_name = {};
    const std::string id33(33, 'i');
    m.msgid = id33;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "MSGID 1*32";
    m.msgid = {};
    m.severity = 8;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "severity 0..7 (section 6.2.1)";
    m.severity = 0;
    m.fac = static_cast<facility>(24);
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "facility 0..23 (section 6.2.1)";
    m.fac = facility::user;

    const sd_element dup[] = {{"a@1", nullptr, 0}, {"a@1", nullptr, 0}};
    m.sd = dup;
    m.sd_count = 2;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "SD-ID at most once (section 6.3.2)";
    const sd_element unregistered[] = {{"exampleSDID", nullptr, 0}};
    m.sd = unregistered;
    m.sd_count = 1;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "SD-ID without @ must be IANA registered";
    const sd_param bad_name[] = {{"a=b", "x"}};
    const sd_element e[] = {{"meta", bad_name, 1}};
    m.sd = e;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "PARAM-NAME excludes '=' (section 6.3.3)";
    const sd_param bad_utf8[] = {{"a", "\xC0\x80"}};
    const sd_element e2[] = {{"meta", bad_utf8, 1}};
    m.sd = e2;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "PARAM-VALUE shortest-form UTF-8";
    m.sd_count = 0;
    m.msg = "\xED\xA0\x80";
    m.msg_utf8 = true;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "BOM-prefixed MSG must be UTF-8 (section 6.4)";
    m.msg = {};
    m.msg_utf8 = false;
    m.sd = nullptr;
    m.sd_count = 1;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "null sd with non-zero sd_count";
    const sd_element null_params[] = {{"meta", nullptr, 1}};
    m.sd = null_params;
    m.sd_count = 1;
    fmt(m, 1024, &st);
    EXPECT_EQ(st, status::invalid_argument) << "null params with non-zero param count";
}

TEST(Rfc5424Format, TruncatesMsgAtTheEndOnCharacterBoundary)
{
    message m;
    m.msg = "abc\xC3\xA9\xC3\xA9"; // "abcéé"
    m.msg_utf8 = true;
    status st = status::ok;
    const std::string full = fmt(m);
    for (std::size_t cap = full.size() - 1; cap > 0; --cap)
    {
        const std::string s = fmt(m, cap, &st);
        if (st == status::no_space)
        {
            EXPECT_LT(cap, std::string("<14>1 - - - - - -").size());
            continue;
        }
        EXPECT_EQ(st, status::truncated) << cap;
        EXPECT_LE(s.size(), cap);
        EXPECT_EQ(full.compare(0, s.size(), s), 0) << "section 6.1: cut at the end";
        parsed_message pm;
        if (s.size() > std::string("<14>1 - - - - - - ").size() + 3)
        {
            EXPECT_EQ(parse(s, pm), status::ok) << s;
        }
    }
}

TEST(Rfc5424Timestamp, MatchesLibcGmtimeOverWholeRange)
{
    // Independent model: the C library's gmtime_r. Property test with a fixed seed.
    std::mt19937_64 rng(5424);
    for (int i = 0; i < 20000; ++i)
    {
        const std::int64_t secs = static_cast<std::int64_t>(rng() % 253402300800ULL); // <= 9999
        const auto us = static_cast<std::uint32_t>(rng() % 1000000);
        char buf[40];
        const std::size_t n = format_timestamp(ts_of(secs, us, 6), buf, sizeof buf);
        ASSERT_EQ(n, 27U);
        std::tm tm{};
        const std::time_t t = static_cast<std::time_t>(secs);
        ASSERT_NE(gmtime_r(&t, &tm), nullptr);
        char expect[96];
        std::snprintf(expect, sizeof expect, "%04d-%02d-%02dT%02d:%02d:%02d.%06uZ",
                      tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
                      tm.tm_sec, us);
        ASSERT_EQ(std::string(buf, n), expect);
        parsed_timestamp pt;
        ASSERT_EQ(parse_timestamp(std::string_view(buf, n), pt), status::ok);
        EXPECT_EQ(pt.unix_seconds, secs);
        EXPECT_EQ(pt.microseconds, us);
    }
}

TEST(Rfc5424Timestamp, EdgeCases)
{
    char b[40];
    auto f = [&](timestamp t) { return std::string(b, format_timestamp(t, b, sizeof b)); };
    EXPECT_EQ(f(ts_of(0, 0, 0)), "1970-01-01T00:00:00Z");
    EXPECT_EQ(f(ts_of(-1, 0, 0)), "1969-12-31T23:59:59Z");
    EXPECT_EQ(f(ts_of(1709164800, 120000, 3)), "2024-02-29T00:00:00.120Z");
    EXPECT_EQ(f(ts_of(253402300799, 999999, 6)), "9999-12-31T23:59:59.999999Z");
    EXPECT_EQ(f(ts_of(253402300800, 0, 0)), "-") << "year 10000 is not 4DIGIT";
    EXPECT_EQ(f(ts_of(0, 0, 0, 5 * 60 + 30)), "1970-01-01T05:30:00+05:30");
    EXPECT_EQ(f(timestamp{}), "-") << "NILVALUE (section 6.2.3)";
    EXPECT_EQ(format_timestamp(ts_of(0, 0, 6), b, 10), 0U);
}

TEST(Rfc5424Timestamp, OnlyRealtimeDomainsGiveWallClockTime)
{
    clock_domain mono{1, clock_kind::monotonic, sync_state::synchronised, 64, 1000000000, 0};
    EXPECT_FALSE(timestamp_from_ticks(123, mono).present);
    clock_domain raw{2, clock_kind::raw_counter, sync_state::unknown, 32, 1000, 0};
    EXPECT_FALSE(timestamp_from_ticks(123, raw).present);
    clock_domain rt_ns{3, clock_kind::realtime_unix, sync_state::synchronised, 64, 0, 0};
    timestamp t = timestamp_from_ticks(1065910455003000000ULL, rt_ns);
    ASSERT_TRUE(t.present);
    EXPECT_EQ(t.unix_seconds, 1065910455);
    EXPECT_EQ(t.microseconds, 3000U);
    EXPECT_EQ(t.frac_digits, 6);
    clock_domain rt_ms{4, clock_kind::realtime_unix, sync_state::unsynchronised, 64, 1000, 0};
    t = timestamp_from_ticks(1065910455003ULL, rt_ms);
    EXPECT_EQ(t.unix_seconds, 1065910455);
    EXPECT_EQ(t.microseconds, 3000U);
    EXPECT_EQ(t.frac_digits, 3);
}

TEST(Rfc6587, OctetCountingFramesAndParsesBack)
{
    char buf[64];
    std::size_t len = 0;
    ASSERT_EQ(frame_octet_counted("<0>1 - - - - - -", buf, sizeof buf, len), status::ok);
    EXPECT_EQ(std::string(buf, len), "16 <0>1 - - - - - -");
    EXPECT_EQ(frame_octet_counted("x", buf, 2, len), status::no_space);
    EXPECT_EQ(frame_octet_counted("", buf, sizeof buf, len), status::invalid_argument);
    // In-place framing: message already at the start of the destination.
    std::memcpy(buf, "<0>1 - - - - - -", 16);
    ASSERT_EQ(frame_octet_counted({buf, 16}, buf, sizeof buf, len), status::ok);
    EXPECT_EQ(std::string(buf, len), "16 <0>1 - - - - - -");

    const std::string stream = "16 <0>1 - - - - - -20 <1>1 - - ";
    std::string_view msg;
    std::size_t used = 0;
    ASSERT_EQ(parse_octet_counted(stream, msg, used), status::ok);
    EXPECT_EQ(msg, "<0>1 - - - - - -");
    EXPECT_EQ(parse_octet_counted(std::string_view(stream).substr(used), msg, used),
              status::would_block);
    EXPECT_EQ(parse_octet_counted("012 abc", msg, used), status::corrupt)
        << "MSG-LEN = NONZERO-DIGIT *DIGIT";
    EXPECT_EQ(parse_octet_counted("12x", msg, used), status::corrupt);
    EXPECT_EQ(parse_octet_counted("123", msg, used), status::would_block);
    EXPECT_EQ(octet_count_overhead(9), 2U);
    EXPECT_EQ(octet_count_overhead(10), 3U);
}
