// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/core/wire.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <vector>

using namespace clio;

TEST(Wire, HeaderRoundTrip)
{
    std::uint8_t buf[64];
    wire::writer w(buf, sizeof buf);
    wire::header h{wire::kind::log, wire::f_timestamp | wire::f_core, 4, 0, 0xBEEF, 10, 0x12345678,
                   0xFFFFFFFE};
    wire::optional_fields o{0x0102030405060708ULL, 3, 0, 7};
    wire::write_header(w, h);
    wire::write_optional(w, h, o);
    ASSERT_EQ(w.size(), 16U + 9U + 1U);
    EXPECT_EQ(buf[0], 1);
    EXPECT_EQ(buf[4], 0xEF); // little-endian module
    EXPECT_EQ(buf[5], 0xBE);
    EXPECT_EQ(buf[8], 0x78);
    EXPECT_EQ(buf[16], 0x08);
    wire::parsed_record p;
    ASSERT_EQ(wire::parse_record({buf, w.size()}, p), status::ok);
    EXPECT_EQ(p.h.module, 0xBEEF);
    EXPECT_EQ(p.h.event_id, 0x12345678U);
    EXPECT_EQ(p.h.sequence, 0xFFFFFFFEU);
    EXPECT_EQ(p.opt.timestamp, 0x0102030405060708ULL);
    EXPECT_EQ(p.opt.clock_domain, 3);
    EXPECT_EQ(p.opt.core, 7);
    EXPECT_EQ(p.args.size, 0U);
}

TEST(Wire, RejectsBodyLongerThanInput)
{
    std::uint8_t buf[16] = {1, 0, 0, 0, 0, 0, 200, 0};
    wire::parsed_record p;
    EXPECT_EQ(wire::parse_record({buf, sizeof buf}, p), status::corrupt);
}

TEST(Wire, RejectsTruncatedOptionalFields)
{
    std::uint8_t buf[20] = {1, wire::f_timestamp, 0, 0, 0, 0, 4, 0};
    wire::parsed_record p;
    EXPECT_EQ(wire::parse_record({buf, sizeof buf}, p), status::corrupt);
}

TEST(Wire, UlebBoundaries)
{
    const std::uint64_t values[] = {0,     1,     127,           128,
                                    16383, 16384, 0xFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL};
    for (auto v : values)
    {
        std::uint8_t buf[16];
        wire::writer w(buf, sizeof buf);
        w.uleb(v);
        wire::reader r(buf, w.size());
        std::uint64_t out = 0;
        ASSERT_TRUE(r.uleb(out));
        EXPECT_EQ(out, v);
    }
}

TEST(Wire, UlebRejectsOverlong)
{
    std::uint8_t buf[11];
    std::fill(std::begin(buf), std::end(buf), 0xFF);
    wire::reader r(buf, sizeof buf);
    std::uint64_t out = 0;
    EXPECT_FALSE(r.uleb(out));
    // 10th byte with bits above 64 set.
    std::uint8_t b2[10] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x02};
    wire::reader r2(b2, sizeof b2);
    EXPECT_FALSE(r2.uleb(out));
}

TEST(Wire, ZigzagRoundTrip)
{
    const std::int64_t values[] = {0, -1, 1, -64, 63, INT64_MIN, INT64_MAX};
    for (auto v : values)
    {
        std::uint8_t buf[16];
        wire::writer w(buf, sizeof buf);
        w.sleb_zigzag(v);
        wire::reader r(buf, w.size());
        std::int64_t out = 0;
        ASSERT_TRUE(r.zigzag(out));
        EXPECT_EQ(out, v);
    }
}

TEST(Wire, WriterNeverOverflows)
{
    std::uint8_t buf[4] = {};
    std::uint8_t guard = 0xAA;
    wire::writer w(buf, 3);
    w.u32(0xFFFFFFFF);
    EXPECT_TRUE(w.overflow());
    EXPECT_EQ(w.size(), 3U);
    EXPECT_EQ(buf[3], 0);
    (void)guard;
}

TEST(Wire, Crc32MatchesReference)
{
    // Check value from the CRC catalogue for "123456789".
    const char* s = "123456789";
    EXPECT_EQ(wire::crc32(s, 9), 0xCBF43926U);
    EXPECT_EQ(wire::crc32(s + 4, 5, wire::crc32(s, 4)), 0xCBF43926U);
}

TEST(Wire, CobsRoundTripRandom)
{
    std::mt19937 rng(1234);
    for (int iter = 0; iter < 2000; ++iter)
    {
        std::vector<std::uint8_t> in(rng() % 700);
        for (auto& b : in)
        {
            b = (rng() % 4 == 0) ? 0 : static_cast<std::uint8_t>(rng());
        }
        std::vector<std::uint8_t> enc(wire::cobs_max_encoded(in.size()));
        std::size_t n = wire::cobs_encode(in.data(), in.size(), enc.data(), enc.size());
        ASSERT_GT(n, 0U);
        for (std::size_t i = 0; i < n; ++i)
        {
            ASSERT_NE(enc[i], 0);
        }
        std::vector<std::uint8_t> dec(in.size() + 1);
        std::size_t m = wire::cobs_decode(enc.data(), n, dec.data(), dec.size());
        ASSERT_EQ(m, in.size());
        dec.resize(m);
        ASSERT_EQ(dec, in);
    }
}

TEST(Wire, CobsKnownVectors)
{
    // Vectors from Cheshire & Baker, "Consistent Overhead Byte Stuffing" (IEEE/ACM ToN 1999)
    // as listed in the Wikipedia COBS article examples.
    struct v
    {
        std::vector<std::uint8_t> in, out;
    };
    std::vector<v> cases = {
        {{0x00}, {0x01, 0x01}},
        {{0x00, 0x00}, {0x01, 0x01, 0x01}},
        {{0x00, 0x11, 0x00}, {0x01, 0x02, 0x11, 0x01}},
        {{0x11, 0x22, 0x00, 0x33}, {0x03, 0x11, 0x22, 0x02, 0x33}},
        {{0x11, 0x22, 0x33, 0x44}, {0x05, 0x11, 0x22, 0x33, 0x44}},
        {{0x11, 0x00, 0x00, 0x00}, {0x02, 0x11, 0x01, 0x01, 0x01}},
    };
    std::vector<std::uint8_t> big(254);
    for (std::size_t i = 0; i < 254; ++i)
    {
        big[i] = static_cast<std::uint8_t>(i + 1);
    }
    std::vector<std::uint8_t> big_out{0xFF};
    big_out.insert(big_out.end(), big.begin(), big.end());
    big_out.push_back(0x01);
    cases.push_back({big, big_out});
    for (auto& c : cases)
    {
        std::vector<std::uint8_t> enc(wire::cobs_max_encoded(c.in.size()) + 1);
        std::size_t n = wire::cobs_encode(c.in.data(), c.in.size(), enc.data(), enc.size());
        enc.resize(n);
        EXPECT_EQ(enc, c.out);
    }
}

TEST(Wire, FrameDetectsCorruption)
{
    std::uint8_t rec[32];
    wire::writer w(rec, sizeof rec);
    wire::write_header(w, wire::header{wire::kind::text, 0, 2, 0, 1, 0, 2, 3});
    std::uint8_t frame[64];
    std::size_t n = wire::frame_record({rec, w.size()}, frame, sizeof frame);
    ASSERT_GT(n, 0U);
    ASSERT_EQ(frame[n - 1], 0);
    std::uint8_t out[64];
    status st{};
    EXPECT_EQ(wire::unframe_record({frame, n - 1}, out, sizeof out, st), w.size());
    EXPECT_EQ(st, status::ok);
    frame[5] ^= 0x01;
    if (frame[5] == 0)
    {
        frame[5] = 0x55;
    }
    EXPECT_EQ(wire::unframe_record({frame, n - 1}, out, sizeof out, st), 0U);
    EXPECT_EQ(st, status::corrupt);
}

TEST(Wire, ParseRecordRejectsInvalidLevel)
{
    std::uint8_t buf[16]{};
    wire::writer w(buf, sizeof buf);
    wire::write_header(w, wire::header{wire::kind::log, 0, CLIO_LEVEL_EMERGENCY, 0, 1, 0, 1, 1});
    wire::parsed_record p{};
    EXPECT_EQ(wire::parse_record({buf, sizeof buf}, p), status::ok);

    buf[2] = CLIO_LEVEL_OFF; // 9 > CLIO_LEVEL_EMERGENCY (8)
    EXPECT_EQ(wire::parse_record({buf, sizeof buf}, p), status::corrupt);

    buf[2] = 0xFF;
    EXPECT_EQ(wire::parse_record({buf, sizeof buf}, p), status::corrupt);
}

TEST(Wire, ReadArgRejectsInvalidBoolean)
{
    const std::uint8_t valid0[2] = {static_cast<std::uint8_t>(wire::tag::boolean), 0};
    const std::uint8_t valid1[2] = {static_cast<std::uint8_t>(wire::tag::boolean), 1};
    const std::uint8_t bad2[2] = {static_cast<std::uint8_t>(wire::tag::boolean), 2};
    const std::uint8_t badff[2] = {static_cast<std::uint8_t>(wire::tag::boolean), 0xFF};

    wire::arg_value a{};
    wire::reader r0(valid0, sizeof valid0);
    ASSERT_EQ(wire::read_arg(r0, a), status::ok);
    EXPECT_EQ(a.u, 0U);

    wire::reader r1(valid1, sizeof valid1);
    ASSERT_EQ(wire::read_arg(r1, a), status::ok);
    EXPECT_EQ(a.u, 1U);

    wire::reader r2(bad2, sizeof bad2);
    EXPECT_EQ(wire::read_arg(r2, a), status::corrupt);

    wire::reader rff(badff, sizeof badff);
    EXPECT_EQ(wire::read_arg(rff, a), status::corrupt);
}

TEST(Wire, PatchU16OverflowAndBoundsSafe)
{
    std::uint8_t buf[4] = {0xAA, 0xBB, 0xCC, 0xDD};
    wire::writer w(buf, sizeof buf);
    w.patch_u16(static_cast<std::size_t>(-1), 0x1234);
    w.patch_u16(3, 0x1234);
    w.patch_u16(4, 0x1234);
    EXPECT_EQ(buf[0], 0xAA);
    EXPECT_EQ(buf[1], 0xBB);
    EXPECT_EQ(buf[2], 0xCC);
    EXPECT_EQ(buf[3], 0xDD);

    w.patch_u16(2, 0x1234);
    EXPECT_EQ(buf[2], 0x34);
    EXPECT_EQ(buf[3], 0x12);

    std::uint8_t tiny[1] = {0xEE};
    wire::writer wt(tiny, sizeof tiny);
    wt.patch_u16(0, 0x5678);
    EXPECT_EQ(tiny[0], 0xEE);
}

TEST(Wire, UnframeRecordReturnsNoSpaceWhenDstTooSmall)
{
    std::uint8_t rec[32];
    wire::writer w(rec, sizeof rec);
    wire::write_header(w, wire::header{wire::kind::text, 0, 2, 0, 1, 0, 2, 3});
    std::uint8_t frame[64];
    const std::size_t n = wire::frame_record({rec, w.size()}, frame, sizeof frame);
    ASSERT_GT(n, 0U);

    std::uint8_t small[19]{}; // record (16) + crc (4) = 20 bytes needed
    status st = status::ok;
    EXPECT_EQ(wire::unframe_record({frame, n - 1}, small, sizeof small, st), 0U);
    EXPECT_EQ(st, status::no_space);

    EXPECT_EQ(wire::unframe_record({frame, n - 1}, small, 0, st), 0U);
    EXPECT_EQ(st, status::no_space);

    // Exact size (20 bytes) succeeds.
    std::uint8_t exact[20]{};
    EXPECT_EQ(wire::unframe_record({frame, n - 1}, exact, sizeof exact, st), w.size());
    EXPECT_EQ(st, status::ok);
}
