// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// traceparent conformance tests derived from W3C Trace Context (Recommendation), section numbers
// in the test names. https://www.w3.org/TR/trace-context/

#include "clio/distributed/w3c.hpp"
#include "test_rng.hpp"

#include <gtest/gtest.h>

#include <random>
#include <regex>
#include <string>

using namespace clio;
using namespace clio::distributed;

namespace
{
const std::string k_trace = "4bf92f3577b34da6a3ce929d0e0e4736";
const std::string k_parent = "00f067aa0ba902b7";

std::string tp(const std::string& v, const std::string& t, const std::string& p,
               const std::string& f)
{
    return v + "-" + t + "-" + p + "-" + f;
}

bool parses(const std::string& s)
{
    traceparent out;
    return parse_traceparent(s, out) == status::ok;
}

std::string hex(const std::uint8_t* b, std::size_t n)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < n; ++i)
    {
        s += d[b[i] >> 4];
        s += d[b[i] & 15];
    }
    return s;
}

// Independent reference validator built from the ABNF with std::regex.
bool reference_valid(const std::string& s)
{
    static const std::regex v00("^00-([0-9a-f]{32})-([0-9a-f]{16})-([0-9a-f]{2})$");
    static const std::regex vhi(
        "^([0-9a-f]{2})-([0-9a-f]{32})-([0-9a-f]{16})-([0-9a-f]{2})(-.*)?$");
    std::smatch m;
    std::string trace;
    std::string parent;
    if (s.rfind("00-", 0) == 0)
    {
        if (!std::regex_match(s, m, v00))
        {
            return false;
        }
        trace = m[1];
        parent = m[2];
    }
    else
    {
        if (!std::regex_match(s, m, vhi) || m[1] == "ff")
        {
            return false;
        }
        trace = m[2];
        parent = m[3];
    }
    return trace != std::string(32, '0') && parent != std::string(16, '0');
}
} // namespace

TEST(W3cTraceparent, Sec3_2_3_ExamplesSampledAndNotSampled)
{
    traceparent out;
    ASSERT_EQ(parse_traceparent(tp("00", k_trace, k_parent, "01"), out), status::ok);
    EXPECT_EQ(out.version, 0);
    EXPECT_EQ(hex(out.trace.bytes, 16), k_trace);
    EXPECT_EQ(hex(out.parent.bytes, 8), k_parent);
    EXPECT_EQ(out.flags, k_flag_sampled);
    ASSERT_EQ(parse_traceparent(tp("00", k_trace, k_parent, "00"), out), status::ok);
    EXPECT_EQ(out.flags, 0);
}

TEST(W3cTraceparent, Sec3_2_2_HexMustBeLowercase)
{
    EXPECT_FALSE(parses(tp("00", "4BF92F3577B34DA6A3CE929D0E0E4736", k_parent, "01")));
    EXPECT_FALSE(parses(tp("00", k_trace, "00F067AA0BA902B7", "01")));
    EXPECT_FALSE(parses(tp("00", k_trace, k_parent, "0A")));
    EXPECT_FALSE(parses(tp("0A", k_trace, k_parent, "01")));
    EXPECT_TRUE(parses(tp("0a", k_trace, k_parent, "01")));
}

TEST(W3cTraceparent, Sec3_2_2_NonHexCharactersRejected)
{
    EXPECT_FALSE(parses(tp("00", "4bf92f3577b34da6a3ce929d0e0e473g", k_parent, "01")));
    EXPECT_FALSE(parses(tp("00", k_trace, "00f067aa0ba902b ", "01")));
    EXPECT_FALSE(parses(tp("00", k_trace, k_parent, "0x")));
    EXPECT_FALSE(parses(tp("00", k_trace, k_parent, "-1")));
}

TEST(W3cTraceparent, Sec3_2_2_3_AllZeroTraceIdInvalid)
{
    EXPECT_FALSE(parses(tp("00", std::string(32, '0'), k_parent, "01")));
}

TEST(W3cTraceparent, Sec3_2_2_4_AllZeroParentIdInvalid)
{
    EXPECT_FALSE(parses(tp("00", k_trace, std::string(16, '0'), "01")));
}

TEST(W3cTraceparent, Sec3_2_2_1_VersionFfForbidden)
{
    EXPECT_FALSE(parses(tp("ff", k_trace, k_parent, "01")));
    EXPECT_FALSE(parses(tp("ff", k_trace, k_parent, "01") + "-extra"));
}

TEST(W3cTraceparent, Sec3_2_2_2_Version00HasExactlyFourFields)
{
    const std::string ok = tp("00", k_trace, k_parent, "01");
    ASSERT_EQ(ok.size(), 55U);
    EXPECT_FALSE(parses(ok.substr(0, 54)));
    EXPECT_FALSE(parses(ok + "-"));
    EXPECT_FALSE(parses(ok + "-what-the-future-will-be-like"));
    EXPECT_FALSE(parses(ok + " "));
    EXPECT_FALSE(parses(" " + ok));
    EXPECT_FALSE(parses(tp("00", k_trace.substr(1), k_parent, "01")));
    EXPECT_FALSE(parses(tp("00", k_trace, k_parent + "0", "1")));
}

TEST(W3cTraceparent, Sec3_2_2_DashDelimiters)
{
    std::string s = tp("00", k_trace, k_parent, "01");
    for (std::size_t pos : {2U, 35U, 52U})
    {
        std::string bad = s;
        bad[pos] = '_';
        EXPECT_FALSE(parses(bad)) << pos;
    }
}

TEST(W3cTraceparent, Sec3_2_4_UnparseableVersionPrefix)
{
    EXPECT_FALSE(parses(""));
    EXPECT_FALSE(parses("0"));
    EXPECT_FALSE(parses("00"));
    EXPECT_FALSE(parses("0-" + k_trace + "-" + k_parent + "-01"));
    EXPECT_FALSE(parses("000-" + k_trace + "-" + k_parent + "-01"));
    EXPECT_FALSE(parses("zz-" + k_trace + "-" + k_parent + "-01"));
}

TEST(W3cTraceparent, Sec3_2_4_HigherVersionParsedAdditively)
{
    traceparent out;
    ASSERT_EQ(
        parse_traceparent(tp("cc", k_trace, k_parent, "01") + "-what-the-future-will-be-like", out),
        status::ok);
    EXPECT_EQ(out.version, 0xcc);
    EXPECT_EQ(hex(out.trace.bytes, 16), k_trace);
    EXPECT_EQ(out.flags, k_flag_sampled);
    EXPECT_TRUE(parses(tp("01", k_trace, k_parent, "00")));        // exactly 55: end of string
    EXPECT_FALSE(parses(tp("cc", k_trace, k_parent, "01") + "x")); // not '-' after flags
    EXPECT_FALSE(parses(tp("cc", k_trace, k_parent, "0")));        // shorter than 55
    EXPECT_FALSE(parses(tp("cc", "4bf92f3577b34da6a3ce929d0e0e473z", k_parent, "01") + "-x"));
    EXPECT_FALSE(parses(tp("cc", std::string(32, '0'), k_parent, "01") + "-x"));
}

TEST(W3cTraceparent, Sec3_2_2_5_2_UnknownFlagsIgnoredAndZeroedOnOutput)
{
    traceparent in;
    ASSERT_EQ(parse_traceparent(tp("00", k_trace, k_parent, "09"), in), status::ok);
    EXPECT_EQ(in.flags, k_flag_sampled);
    ASSERT_EQ(parse_traceparent(tp("00", k_trace, k_parent, "fe"), in), status::ok);
    EXPECT_EQ(in.flags, 0);
    span_context c = to_remote_context(in);
    c.flags = 0xFF;
    char out[64];
    ASSERT_EQ(format_traceparent(c, out, sizeof out), 55U);
    EXPECT_EQ(std::string(out).substr(53), "01");
}

TEST(W3cTraceparent, Sec3_4_FormatIsVersion00WithCurrentSpanAsParentId)
{
    clio_test::seeded_rng rng(11);
    span_context c;
    ASSERT_EQ(start_root(rng.source(), false, c), status::ok);
    char out[56];
    ASSERT_EQ(format_traceparent(c, out, sizeof out), 55U);
    EXPECT_EQ(std::string(out), tp("00", hex(c.trace.bytes, 16), hex(c.span.bytes, 8), "00"));
    EXPECT_EQ(format_traceparent(c, out, 55), 0U);              // no room for NUL
    EXPECT_EQ(format_traceparent(span_context{}, out, 56), 0U); // invalid ids never emitted
}

TEST(W3cTraceparent, Sec3_2_RoundTripProperty)
{
    clio_test::seeded_rng rng(12);
    for (int i = 0; i < 5000; ++i)
    {
        span_context c;
        ASSERT_EQ(start_root(rng.source(), (i & 1) != 0, c), status::ok);
        char out[56];
        ASSERT_EQ(format_traceparent(c, out, sizeof out), 55U);
        ASSERT_TRUE(reference_valid(out)) << out;
        traceparent back;
        ASSERT_EQ(parse_traceparent(out, back), status::ok);
        EXPECT_EQ(back.trace, c.trace);
        EXPECT_EQ(back.parent, c.span);
        EXPECT_EQ(back.flags, c.flags);
    }
}

// Random single- and multi-character mutations of valid headers (versions 00 and higher),
// compared with the regex reference built directly from the 3.2.2 ABNF and the 3.2.4 rules.
TEST(W3cTraceparent, Sec3_2_MutationsAgreeWithReferenceValidator)
{
    std::mt19937 rng(2021);
    const std::string alphabet = "0123456789abcdefABCDEFxz-_ \t";
    int accepted = 0;
    for (int i = 0; i < 20000; ++i)
    {
        std::string s = tp((i % 3 == 0) ? "7f" : "00", k_trace, k_parent, "01");
        if (i % 5 == 0)
        {
            s += "-ext";
        }
        const int edits = 1 + static_cast<int>(rng() % 3);
        for (int e = 0; e < edits; ++e)
        {
            const std::size_t pos = rng() % (s.size() + 1);
            switch (rng() % 4)
            {
                case 0:
                    if (pos < s.size())
                    {
                        s[pos] = alphabet[rng() % alphabet.size()];
                    }
                    break;
                case 1: s.insert(pos, 1, alphabet[rng() % alphabet.size()]); break;
                case 2:
                    if (pos < s.size())
                    {
                        s.erase(pos, 1);
                    }
                    break;
                default:
                    if (pos < s.size())
                    {
                        s[pos] = '0';
                    }
                    break;
            }
        }
        if (i % 97 == 0)
        {
            s.replace(3, 32, std::string(32, '0'));
        }
        const bool want = reference_valid(s);
        traceparent out;
        ASSERT_EQ(parse_traceparent(s, out) == status::ok, want) << "'" << s << "'";
        accepted += want ? 1 : 0;
    }
    EXPECT_GT(accepted, 100); // the mutation mix exercises both outcomes
}
