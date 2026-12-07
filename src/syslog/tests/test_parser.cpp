// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Strict parser conformance. Section numbers refer to RFC 5424 unless stated otherwise.

#include "clio/syslog/parser.hpp"

#include <gtest/gtest.h>

#include <random>
#include <string>

using namespace clio;
using namespace clio::syslog;

namespace
{
const std::string bom = "\xEF\xBB\xBF";

status p(const std::string& s)
{
    parsed_message m;
    return parse(s, m);
}

struct bad_case
{
    const char* why;
    std::string text;
};
} // namespace

TEST(Rfc5424Parse, AcceptsSection65Examples)
{
    parsed_message m;
    const std::string ex1 = "<34>1 2003-10-11T22:14:15.003Z mymachine.example.com su - ID47 - " +
                            bom + "'su root' failed for lonvick on /dev/pts/8";
    ASSERT_EQ(parse(ex1, m), status::ok); // views point into ex1
    EXPECT_EQ(m.facility, 4);
    EXPECT_EQ(m.severity, 2);
    EXPECT_EQ(m.version, 1);
    EXPECT_EQ(m.hostname, "mymachine.example.com");
    EXPECT_EQ(m.app_name, "su");
    EXPECT_TRUE(m.procid.empty());
    EXPECT_EQ(m.msgid, "ID47");
    EXPECT_TRUE(m.msg_bom);
    EXPECT_EQ(m.msg, "'su root' failed for lonvick on /dev/pts/8");
    EXPECT_EQ(m.ts.unix_seconds, 1065910455);
    EXPECT_EQ(m.ts.microseconds, 3000U);

    ASSERT_EQ(parse("<165>1 2003-08-24T05:14:15.000003-07:00 192.0.2.1 myproc 8710 - - %% It's "
                    "time to make the do-nuts.",
                    m),
              status::ok);
    EXPECT_EQ(m.ts.offset_minutes, -420);
    EXPECT_EQ(m.ts.unix_seconds, 1061727255);
    EXPECT_EQ(m.ts.microseconds, 3U);
    EXPECT_FALSE(m.msg_bom);

    ASSERT_EQ(parse("<165>1 2003-10-11T22:14:15.003Z mymachine.example.com evntslog - ID47 "
                    "[exampleSDID@32473 iut=\"3\" eventSource=\"Application\" eventID=\"1011\"]"
                    "[examplePriority@32473 class=\"high\"]",
                    m),
              status::ok);
    EXPECT_EQ(m.sd_elements, 2U);
    EXPECT_FALSE(m.has_msg);
}

TEST(Rfc5424Parse, Section635Example3SpaceEndsStructuredData)
{
    // "]SP[" ends STRUCTURED-DATA; the second element becomes MSG.
    parsed_message m;
    ASSERT_EQ(parse("<165>1 - h a - - [exampleSDID@32473 iut=\"3\"] [examplePriority@32473 "
                    "class=\"high\"]",
                    m),
              status::ok);
    EXPECT_EQ(m.sd_elements, 1U);
    EXPECT_EQ(m.msg, "[examplePriority@32473 class=\"high\"]");
}

TEST(Rfc5424Parse, RejectsMalformedMessages)
{
    const std::string ok_tail = " - - - - - -";
    const bad_case cases[] = {
        {"empty", ""},
        {"6.2.1 PRI missing", "1 - - - - - -"},
        {"6.2.1 PRI empty", "<>1" + ok_tail},
        {"6.2.1 PRI > 191", "<192>1" + ok_tail},
        {"6.2.1 PRI four digits", "<1000>1" + ok_tail},
        {"6.2.1 leading zero", "<034>1" + ok_tail},
        {"6.2.1 leading zero 00", "<00>1" + ok_tail},
        {"6.2.1 PRI unterminated", "<34" + ok_tail},
        {"6.2.2 VERSION missing", "<34> - - - - - -"},
        {"6.2.2 VERSION leading zero", "<34>01" + ok_tail},
        {"6.2.2 VERSION 0", "<34>0" + ok_tail},
        {"6.2.2 VERSION four digits", "<34>1000" + ok_tail},
        {"6 missing SP after VERSION", "<34>1- - - - - -"},
        {"6 missing fields", "<34>1 - - -"},
        {"6 double SP", "<34>1  - - - - -"},
        {"6.2.3 lower-case t", "<34>1 2003-10-11t22:14:15Z - - - - -"},
        {"6.2.3 lower-case z", "<34>1 2003-10-11T22:14:15z - - - - -"},
        {"6.2.3 leap second", "<34>1 2016-12-31T23:59:60Z - - - - -"},
        {"6.2.3.1 example 5: 9 fraction digits",
         "<34>1 2003-08-24T05:14:15.000000003-07:00 - - - - -"},
        {"6.2.3 empty fraction", "<34>1 2003-08-24T05:14:15.Z - - - - -"},
        {"6.2.3 no offset", "<34>1 2003-08-24T05:14:15 - - - - -"},
        {"RFC 3339 5.7 Feb 30", "<34>1 2003-02-30T05:14:15Z - - - - -"},
        {"RFC 3339 5.7 Feb 29 non-leap", "<34>1 2023-02-29T05:14:15Z - - - - -"},
        {"RFC 3339 hour 24", "<34>1 2003-02-01T24:00:00Z - - - - -"},
        {"RFC 3339 month 13", "<34>1 2003-13-01T00:00:00Z - - - - -"},
        {"RFC 3339 offset hour 24", "<34>1 2003-02-01T00:00:00+24:00 - - - - -"},
        {"RFC 3339 short year", "<34>1 203-02-01T00:00:00Z - - - - -"},
        {"6 HOSTNAME > 255", "<34>1 - " + std::string(256, 'h') + " - - - -"},
        {"6 HOSTNAME non-ASCII", "<34>1 - h\xC3\xA9 - - - -"},
        {"6 HOSTNAME DEL", "<34>1 - h\x7F - - - -"},
        {"6 APP-NAME > 48", "<34>1 - - " + std::string(49, 'a') + " - - -"},
        {"6 PROCID > 128", "<34>1 - - - " + std::string(129, 'p') + " - -"},
        {"6 MSGID > 32", "<34>1 - - - - " + std::string(33, 'm') + " -"},
        {"6.3 SD missing", "<34>1 - - - - -"},
        {"6.3.5 example 4: SP after [", "<34>1 - - - - - [ exampleSDID@32473 iut=\"3\"]"},
        {"6.3.1 unterminated element", "<34>1 - - - - - [a@1 x=\"1\""},
        {"6.3.2 duplicate SD-ID", "<34>1 - - - - - [a@1][a@1]"},
        {"6.3.2 unregistered SD-ID", "<34>1 - - - - - [exampleSDID iut=\"3\"]"},
        {"6.3.2 empty name before @", "<34>1 - - - - - [@32473]"},
        {"6.3.2 PEN not numeric", "<34>1 - - - - - [a@32x73]"},
        {"6.3.2 PEN missing", "<34>1 - - - - - [a@]"},
        {"6.3.2 SD-NAME > 32", "<34>1 - - - - - [" + std::string(30, 'n') + "@1234]"},
        {"6.3.3 unescaped ]", "<34>1 - - - - - [a@1 x=\"a]b\"]"},
        {"6.3.3 PARAM-NAME empty", "<34>1 - - - - - [a@1 =\"1\"]"},
        {"6.3.3 PARAM-VALUE unquoted", "<34>1 - - - - - [a@1 x=1]"},
        {"6.3.3 PARAM-VALUE unterminated", "<34>1 - - - - - [a@1 x=\"1]"},
        {"6.3.3 PARAM-VALUE overlong UTF-8", "<34>1 - - - - - [a@1 x=\"\xC0\xAF\"]"},
        {"6.3.3 PARAM-VALUE surrogate", "<34>1 - - - - - [a@1 x=\"\xED\xA0\x80\"]"},
        {"6.3 trailing junk after SD", "<34>1 - - - - - [a@1]x"},
        {"6.4 BOM then invalid UTF-8", "<34>1 - - - - - - " + bom + "\xFF"},
        {"6.4 BOM then truncated sequence", "<34>1 - - - - - - " + bom + "\xE2\x82"},
        {"6.4 BOM then code point > U+10FFFF", "<34>1 - - - - - - " + bom + "\xF4\x90\x80\x80"},
    };
    for (const auto& c : cases)
    {
        EXPECT_EQ(p(c.text), status::corrupt) << c.why << ": " << c.text;
    }
}

TEST(Rfc5424Parse, AcceptsEdgeValues)
{
    EXPECT_EQ(p("<0>1 - - - - - -"), status::ok);
    EXPECT_EQ(p("<191>1 - - - - - -"), status::ok);
    EXPECT_EQ(p("<13>1 2024-02-29T23:59:59.999999+14:00 h a p m -"), status::ok);
    EXPECT_EQ(p("<13>1 - " + std::string(255, 'h') + " " + std::string(48, 'a') + " " +
                std::string(128, 'p') + " " + std::string(32, 'm') + " -"),
              status::ok);
    EXPECT_EQ(p("<13>1 - - - - - [timeQuality tzKnown=\"1\" isSynced=\"0\"][meta][origin]"),
              status::ok);
    EXPECT_EQ(p("<13>1 - - - - - [a@1.2.3 x=\"\" y=\"\\q \\\\ \\\" \\]\"]"), status::ok)
        << "section 6.3.3: invalid escapes are literal";
    EXPECT_EQ(p("<13>1 - - - - - - \xFF\xFE any octets"), status::ok) << "MSG-ANY";
    EXPECT_EQ(p("<13>1 - - - - - - "), status::ok) << "empty MSG after SP";
    EXPECT_EQ(p("<13>2 - - - - - -"), status::unsupported) << "well-formed, other VERSION";
}

TEST(Rfc5424Parse, RandomMutationsNeverCrashAndAreDeterministic)
{
    const std::string base = "<165>1 2003-10-11T22:14:15.003Z mymachine.example.com evntslog - "
                             "ID47 [exampleSDID@32473 iut=\"3\" eventSource=\"App\\]\"] " +
                             bom + "An application event log entry...";
    ASSERT_EQ(p(base), status::ok);
    std::mt19937 rng(6587);
    const char alphabet[] = "<>[]\"\\= -:.TZ019@a\xEF\xBB\xBF\xC3\x80";
    unsigned accepted = 0;
    for (int i = 0; i < 50000; ++i)
    {
        std::string s = base;
        const int edits = 1 + static_cast<int>(rng() % 3);
        for (int e = 0; e < edits && !s.empty(); ++e)
        {
            const std::size_t at = rng() % s.size();
            switch (rng() % 3)
            {
                case 0: s[at] = alphabet[rng() % (sizeof alphabet - 1)]; break;
                case 1: s.erase(at, 1); break;
                default: s.insert(at, 1, alphabet[rng() % (sizeof alphabet - 1)]); break;
            }
        }
        parsed_message a;
        parsed_message b;
        const status sa = parse(s, a);
        ASSERT_EQ(sa, parse(s, b));
        if (sa == status::ok)
        {
            ++accepted;
            // Accepted messages honour the invariants the parser promises.
            EXPECT_LE(a.prival, 191);
            EXPECT_LE(a.hostname.size(), 255U);
            EXPECT_EQ(for_each_sd_param(a.structured_data, [](std::string_view, std::string_view,
                                                              std::string_view) {}),
                      status::ok);
        }
    }
    EXPECT_GT(accepted, 0U);
}

TEST(Rfc5424Parse, VersionWidenedToUint16AndOctetCountedNoOverflow)
{
    parsed_message pm;
    EXPECT_EQ(parse("<14>257 - - - - - -", pm), status::unsupported);
    EXPECT_EQ(pm.version, 257U);
    EXPECT_EQ(parse("<14>999 - - - - - -", pm), status::unsupported);
    EXPECT_EQ(pm.version, 999U);

    std::string_view msg;
    std::size_t consumed = 0;
    EXPECT_EQ(parse_octet_counted("999999999999999999999999999999 <14>1 - - - - - -", msg,
                                  consumed, ~std::size_t{0}),
              status::corrupt);
    EXPECT_EQ(consumed, 0U);
}
