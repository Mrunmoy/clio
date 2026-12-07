// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// tracestate conformance tests derived from W3C Trace Context sections 3.3 and 3.5.

#include "clio/distributed/w3c.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace clio;
using namespace clio::distributed;

namespace
{
std::vector<std::pair<std::string, std::string>> members(const tracestate& t)
{
    std::vector<std::pair<std::string, std::string>> out;
    for (std::size_t i = 0; i < t.size(); ++i)
    {
        out.emplace_back(std::string(t.key(i)), std::string(t.value(i)));
    }
    return out;
}

std::string formatted(const tracestate& t, std::size_t limit = 512)
{
    char buf[1100];
    const std::size_t n = t.format(buf, sizeof buf, limit);
    return std::string(buf, n);
}

std::string many_members(int n)
{
    std::string s;
    for (int i = 0; i < n; ++i)
    {
        s += (i != 0 ? "," : "") + std::string("k") + std::to_string(i) + "=v";
    }
    return s;
}
} // namespace

TEST(W3cTracestate, Sec3_3_2_Examples)
{
    tracestate t;
    ASSERT_EQ(t.parse("rojo=00f067aa0ba902b7"), status::ok);
    ASSERT_EQ(t.size(), 1U);
    ASSERT_EQ(t.parse("rojo=00f067aa0ba902b7,congo=t61rcWkgMzE"), status::ok);
    EXPECT_EQ(formatted(t), "rojo=00f067aa0ba902b7,congo=t61rcWkgMzE");
    std::string_view v;
    ASSERT_TRUE(t.get("congo", v));
    EXPECT_EQ(v, "t61rcWkgMzE");
    EXPECT_FALSE(t.get("missing", v));
}

TEST(W3cTracestate, Sec3_3_1_3_1_SimpleKeys)
{
    EXPECT_TRUE(tracestate::valid_key("a"));
    EXPECT_TRUE(tracestate::valid_key("my-tracing_system*/2"));
    EXPECT_TRUE(tracestate::valid_key(std::string(256, 'a')));
    EXPECT_FALSE(tracestate::valid_key(std::string(257, 'a')));
    EXPECT_FALSE(tracestate::valid_key(""));
    EXPECT_FALSE(tracestate::valid_key("Rojo")); // uppercase
    EXPECT_FALSE(tracestate::valid_key("1abc")); // simple key must start with lcalpha
    EXPECT_FALSE(tracestate::valid_key("_abc"));
    EXPECT_FALSE(tracestate::valid_key("ab.c"));
    EXPECT_FALSE(tracestate::valid_key("ab c"));
}

TEST(W3cTracestate, Sec3_3_1_3_1_MultiTenantKeys)
{
    EXPECT_TRUE(tracestate::valid_key("tenant@system"));
    EXPECT_TRUE(tracestate::valid_key("1tenant@sys"));
    EXPECT_TRUE(tracestate::valid_key(std::string(241, 'a') + "@" + std::string(14, 'b')));
    EXPECT_FALSE(tracestate::valid_key(std::string(242, 'a') + "@b"));
    EXPECT_FALSE(tracestate::valid_key("a@" + std::string(15, 'b')));
    EXPECT_FALSE(tracestate::valid_key("@sys"));
    EXPECT_FALSE(tracestate::valid_key("tenant@"));
    EXPECT_FALSE(tracestate::valid_key("tenant@1sys")); // system-id starts with lcalpha
    EXPECT_FALSE(tracestate::valid_key("a@b@c"));
    EXPECT_FALSE(tracestate::valid_key("_t@sys"));
}

TEST(W3cTracestate, Sec3_3_1_3_2_Values)
{
    EXPECT_TRUE(tracestate::valid_value("x"));
    EXPECT_TRUE(tracestate::valid_value("a b"));
    EXPECT_TRUE(tracestate::valid_value(" lead"));
    EXPECT_TRUE(tracestate::valid_value(std::string(256, 'v')));
    EXPECT_FALSE(tracestate::valid_value(std::string(257, 'v')));
    EXPECT_FALSE(tracestate::valid_value(""));
    EXPECT_FALSE(tracestate::valid_value("trail "));
    EXPECT_FALSE(tracestate::valid_value("a,b"));
    EXPECT_FALSE(tracestate::valid_value("a=b"));
    EXPECT_FALSE(tracestate::valid_value("tab\there"));
    EXPECT_FALSE(tracestate::valid_value("del\x7f"));
    EXPECT_FALSE(tracestate::valid_value("\xc3\xa9"));
}

TEST(W3cTracestate, Sec3_3_1_1_OptionalWhitespaceAndEmptyMembers)
{
    tracestate t;
    ASSERT_EQ(t.parse(" a=1 ,, \t,b=2 \t, "), status::ok);
    EXPECT_EQ(members(t),
              (std::vector<std::pair<std::string, std::string>>{{"a", "1"}, {"b", "2"}}));
    ASSERT_EQ(t.parse(""), status::ok); // empty header accepted
    EXPECT_EQ(t.size(), 0U);
    EXPECT_EQ(formatted(t), "");
    ASSERT_EQ(t.parse("   "), status::ok);
    EXPECT_EQ(t.size(), 0U);
}

TEST(W3cTracestate, Sec3_3_1_1_InvalidHeaderDiscardedWhole)
{
    tracestate t;
    for (const char* bad : {"a", "a=", "=v", "A=1", "a=1,b", "a=1,a=2", "a=x=y", "a =1"})
    {
        ASSERT_EQ(t.parse("ok=1"), status::ok);
        EXPECT_EQ(t.parse(bad), status::invalid_argument) << bad;
        EXPECT_EQ(t.size(), 0U) << bad;
    }
}

TEST(W3cTracestate, Sec3_3_1_2_AtMost32Members)
{
    tracestate t;
    ASSERT_EQ(t.parse(many_members(32)), status::ok);
    EXPECT_EQ(t.size(), 32U);
    EXPECT_EQ(t.parse(many_members(33)), status::invalid_argument);
}

TEST(W3cTracestate, Sec3_3_1_4_DuplicateKeysInvalid)
{
    tracestate t;
    EXPECT_EQ(t.parse("congo=1,rojo=2,congo=3"), status::invalid_argument);
}

TEST(W3cTracestate, Sec3_3_1_1_MultipleFieldsCombinedInOrder)
{
    tracestate t;
    const std::string_view fields[] = {"a=1, b=2", "", "c=3"};
    ASSERT_EQ(t.parse(fields, 3), status::ok);
    EXPECT_EQ(formatted(t), "a=1,b=2,c=3");
    const std::string_view dup[] = {"a=1", "a=2"};
    EXPECT_EQ(t.parse(dup, 2), status::invalid_argument);
}

TEST(W3cTracestate, Sec3_5_MutationsMoveModifiedKeyToFront)
{
    tracestate t;
    ASSERT_EQ(t.parse("rojo=00f067aa0ba902b7,congo=t61rcWkgMzE"), status::ok);
    ASSERT_EQ(t.set("congo", "ucfJifl5GOE"), status::ok); // example of 3.1.3
    EXPECT_EQ(formatted(t), "congo=ucfJifl5GOE,rojo=00f067aa0ba902b7");
    ASSERT_EQ(t.set("new", "x"), status::ok);
    EXPECT_EQ(formatted(t), "new=x,congo=ucfJifl5GOE,rojo=00f067aa0ba902b7");
    ASSERT_EQ(t.erase("congo"), status::ok);
    EXPECT_EQ(formatted(t), "new=x,rojo=00f067aa0ba902b7");
    EXPECT_EQ(t.erase("congo"), status::not_found);
    EXPECT_EQ(t.set("Bad", "x"), status::invalid_argument);
    EXPECT_EQ(t.set("k", "a,b"), status::invalid_argument);
    // Updating with a value that aliases internal storage.
    std::string_view v;
    ASSERT_TRUE(t.get("rojo", v));
    ASSERT_EQ(t.set("rojo", v), status::ok);
    EXPECT_EQ(formatted(t), "rojo=00f067aa0ba902b7,new=x");
}

TEST(W3cTracestate, Sec3_3_1_5_TruncationRemovesLongEntriesFirstThenFromEnd)
{
    tracestate t;
    const std::string long_v(200, 'L');
    ASSERT_EQ(t.parse("a=1,big=" + long_v + ",b=2,c=3"), status::ok);
    // Limit 20: the >128 entry goes first, then entries from the end until it fits.
    EXPECT_EQ(formatted(t, 20), "a=1,b=2,c=3");
    EXPECT_EQ(formatted(t, 7), "a=1,b=2");
    EXPECT_EQ(formatted(t, 2), "");
    EXPECT_EQ(formatted(t, 1000), "a=1,big=" + long_v + ",b=2,c=3");
    // Storage limit on parse: keys + values beyond CLIO_TRACESTATE_MAX_BYTES.
    std::string s = "first=1";
    for (int i = 0; i < 3; ++i)
    {
        s += ",l" + std::to_string(i) + "=" + std::string(200, 'x');
    }
    s += ",last=2";
    ASSERT_EQ(t.parse(s), status::truncated);
    std::string_view v;
    EXPECT_TRUE(t.get("first", v));
    EXPECT_TRUE(t.get("last", v)); // short entries survive; long ones dropped from the end
    EXPECT_TRUE(t.get("l0", v));
    EXPECT_FALSE(t.get("l2", v));
}

TEST(W3cTracestate, SetLongMemberEvictsOldMembersNotNewMember)
{
    tracestate t;
    // Fill with ~400 bytes of short members (each <= 128 bytes).
    for (int i = 0; i < 10; ++i)
    {
        const std::string k = "k" + std::to_string(i);
        const std::string v(38, static_cast<char>('a' + i));
        ASSERT_EQ(t.set(k, v), status::ok);
    }
    // Insert a new member > k_long_member (200 bytes); total exceeds k_max_bytes (512).
    // Old members must be evicted from the end, NOT the newly inserted index 0.
    const std::string big_v(200, 'Z');
    EXPECT_EQ(t.set("mine", big_v), status::truncated);
    ASSERT_GT(t.size(), 0U);
    EXPECT_EQ(t.key(0), "mine");
    EXPECT_EQ(t.value(0), big_v);
}

TEST(W3cTracestate, Sec3_5_SetOnFullListDropsLastMember)
{
    tracestate t;
    ASSERT_EQ(t.parse(many_members(32)), status::ok);
    EXPECT_EQ(t.set("new", "1"), status::truncated);
    EXPECT_EQ(t.size(), 32U);
    EXPECT_EQ(t.key(0), "new");
    std::string_view v;
    EXPECT_FALSE(t.get("k31", v));
    EXPECT_EQ(t.set("k0", "2"), status::ok); // update: no growth
    EXPECT_EQ(t.key(0), "k0");
}

// Random valid lists: random set/erase sequences match a vector model of the 3.5 rules, and
// format followed by parse returns the same members.
TEST(W3cTracestate, RoundTripAndMutationModelProperty)
{
    std::mt19937 rng(31337);
    const std::string kchars = "abcdefghijklmnopqrstuvwxyz0123456789_-*/";
    const std::string vchars = "ABCxyz019 !\"#$%&'()*+-./:;<>?@[\\]^_`{|}~";
    auto rand_key = [&]
    {
        std::string k(1, static_cast<char>('a' + rng() % 26));
        const int n = static_cast<int>(rng() % 6);
        for (int i = 0; i < n; ++i)
        {
            k += kchars[rng() % kchars.size()];
        }
        if (rng() % 4 == 0)
        {
            k += "@" + std::string(1, static_cast<char>('a' + rng() % 26));
        }
        return k;
    };
    auto rand_value = [&]
    {
        std::string v;
        const int n = static_cast<int>(rng() % 8);
        for (int i = 0; i < n; ++i)
        {
            v += vchars[rng() % vchars.size()];
        }
        v += 'z';
        return v;
    };
    for (int round = 0; round < 300; ++round)
    {
        std::vector<std::pair<std::string, std::string>> model;
        tracestate t;
        for (int op = 0; op < 60; ++op)
        {
            if (rng() % 4 == 0 && !model.empty())
            {
                const auto victim = model[rng() % model.size()].first;
                ASSERT_EQ(t.erase(victim), status::ok);
                model.erase(std::find_if(model.begin(), model.end(),
                                         [&](const auto& m) { return m.first == victim; }));
            }
            else
            {
                const std::string k = rand_key();
                const std::string v = rand_value();
                const status st = t.set(k, v);
                auto it = std::find_if(model.begin(), model.end(),
                                       [&](const auto& m) { return m.first == k; });
                if (it != model.end())
                {
                    model.erase(it);
                }
                model.insert(model.begin(), {k, v});
                if (model.size() > 32)
                {
                    model.pop_back();
                    EXPECT_EQ(st, status::truncated);
                }
                else
                {
                    EXPECT_EQ(st, status::ok);
                }
            }
            ASSERT_EQ(members(t), model) << "round " << round << " op " << op;
        }
        tracestate back;
        ASSERT_EQ(back.parse(formatted(t, 100000)), status::ok);
        EXPECT_EQ(members(back), model);
    }
}
