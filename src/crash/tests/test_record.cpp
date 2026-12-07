// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/record.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <random>
#include <vector>

using namespace clio;
using namespace clio::crash;

namespace
{
// Independent bitwise CRC-32 (zlib) model.
std::uint32_t ref_crc(const std::uint8_t* p, std::size_t n)
{
    std::uint32_t c = 0xFFFFFFFFU;
    for (std::size_t i = 0; i < n; ++i)
    {
        c ^= p[i];
        for (int k = 0; k < 8; ++k)
        {
            c = (c >> 1U) ^ ((c & 1U) != 0 ? 0xEDB88320U : 0U);
        }
    }
    return ~c;
}

std::uint32_t le32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16)) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

void reseal(std::vector<std::uint8_t>& b)
{
    const std::size_t len = b[8] | (b[9] << 8);
    const std::uint32_t c = ref_crc(b.data(), len - 4);
    std::memcpy(b.data() + len - 4, &c, 4);
}

struct recorder final : record_visitor
{
    record_header h;
    std::vector<std::pair<int, std::uint64_t>> regs;
    std::vector<std::pair<int, std::uint32_t>> status;
    std::vector<std::uint64_t> addrs;
    std::vector<int> unknown;
    std::string note, ctx_name, build;
    std::uint32_t ctx_id = 0, fr = 0;
    std::uint64_t time[2]{}, bounds[3]{}, snap_start = 0, nested_pc = 0;
    std::vector<std::uint8_t> snap;
    int nested_depth = -1;

    void on_header(const record_header& x) noexcept override
    {
        h = x;
    }
    void on_register(std::uint8_t id, std::uint64_t v) noexcept override
    {
        regs.emplace_back(id, v);
    }
    void on_fault_status(std::uint8_t id, std::uint32_t v) noexcept override
    {
        status.emplace_back(id, v);
    }
    void on_fault_address(std::uint64_t a, address_source) noexcept override
    {
        addrs.push_back(a);
    }
    void on_note(bytes_view b) noexcept override
    {
        note.assign(reinterpret_cast<const char*>(b.data), b.size);
    }
    void on_context(std::uint32_t id, bytes_view n) noexcept override
    {
        ctx_id = id;
        ctx_name.assign(reinterpret_cast<const char*>(n.data), n.size);
    }
    void on_build_id(bytes_view b) noexcept override
    {
        build.assign(reinterpret_cast<const char*>(b.data), b.size);
    }
    void on_time(std::uint64_t b, std::uint64_t t, std::uint8_t) noexcept override
    {
        time[0] = b;
        time[1] = t;
    }
    void on_stack_bounds(std::uint64_t b, std::uint64_t l, std::uint64_t s) noexcept override
    {
        bounds[0] = b;
        bounds[1] = l;
        bounds[2] = s;
    }
    void on_stack_snapshot(std::uint64_t a, bytes_view b) noexcept override
    {
        snap_start = a;
        snap.assign(b.data, b.data + b.size);
    }
    void on_nested(std::uint8_t d, fault_kind, std::uint64_t pc) noexcept override
    {
        nested_depth = d;
        nested_pc = pc;
    }
    void on_flight_recorder(std::uint32_t id) noexcept override
    {
        fr = id;
    }
    void on_unknown(std::uint8_t t, bytes_view) noexcept override
    {
        unknown.push_back(t);
    }
};

std::vector<std::uint8_t> sample_record()
{
    std::vector<std::uint8_t> buf(512);
    record_writer w({buf.data(), buf.size()});
    record_header h;
    h.arch = arch_id::armv7em;
    h.kind = fault_kind::usagefault;
    h.flags = flag::frame_valid;
    h.core = 2;
    h.sequence = 0xA1B2C3D4U;
    EXPECT_TRUE(w.begin(h));
    const std::uint8_t ids[] = {reg_m::pc, reg_m::lr, reg_m::sp};
    const std::uint64_t vals[] = {0x08000ABCU, 0x08000A35U, 0x20001000U};
    EXPECT_TRUE(w.add_registers(ids, vals, 3));
    const std::uint8_t sids[] = {fsr_m::cfsr, fsr_m::hfsr};
    const std::uint32_t svals[] = {0x02000000U, 0x40000000U};
    EXPECT_TRUE(w.add_status(sids, svals, 2));
    EXPECT_TRUE(w.add_fault_address(0xCCCCCCCCU, address_source::bfar));
    EXPECT_TRUE(w.add(tlv::note, "boom", 4));
    const std::uint8_t unknown_val[] = {1, 2, 3};
    EXPECT_TRUE(w.add(static_cast<tlv>(200), unknown_val, 3));
    std::uint8_t* p = w.open(tlv::stack_snapshot, 8 + 4);
    EXPECT_NE(p, nullptr);
    const std::uint8_t snap[12] = {0x00, 0x10, 0, 0x20, 0, 0, 0, 0, 0xEF, 0xBE, 0xAD, 0xDE};
    std::memcpy(p, snap, sizeof snap);
    w.commit();
    const bytes_view r = w.finish();
    return {r.data, r.data + r.size};
}
} // namespace

TEST(CrashRecord, HeaderLayoutMatchesSpec)
{
    const auto rec = sample_record();
    ASSERT_GE(rec.size(), k_min_record);
    EXPECT_EQ(std::memcmp(rec.data(), "CLCR", 4), 0);
    EXPECT_EQ(rec[4], 1);
    EXPECT_EQ(rec[5], 3); // armv7e-m
    EXPECT_EQ(rec[6], 4); // usagefault
    EXPECT_EQ(rec[7], 1); // frame_valid
    EXPECT_EQ(rec[8] | (rec[9] << 8), static_cast<int>(rec.size()));
    EXPECT_EQ(rec[10], 2);
    EXPECT_EQ(rec[11], 0);
    EXPECT_EQ(le32(rec.data() + 12), 0xA1B2C3D4U);
    EXPECT_EQ(le32(rec.data() + rec.size() - 4), ref_crc(rec.data(), rec.size() - 4));
    // First TLV: registers, 3 * 9 bytes, PC first.
    EXPECT_EQ(rec[16], 1);
    EXPECT_EQ(rec[17] | (rec[18] << 8), 27);
    EXPECT_EQ(rec[19], reg_m::pc);
    EXPECT_EQ(le32(rec.data() + 20), 0x08000ABCU);
}

TEST(CrashRecord, RoundTripThroughVisitor)
{
    const auto rec = sample_record();
    recorder r;
    ASSERT_EQ(parse({rec.data(), rec.size()}, r), status::ok);
    EXPECT_EQ(r.h.arch, arch_id::armv7em);
    EXPECT_EQ(r.h.sequence, 0xA1B2C3D4U);
    ASSERT_EQ(r.regs.size(), 3U);
    EXPECT_EQ(r.regs[0].second, 0x08000ABCU);
    ASSERT_EQ(r.status.size(), 2U);
    EXPECT_EQ(r.status[1].second, 0x40000000U);
    ASSERT_EQ(r.addrs.size(), 1U);
    EXPECT_EQ(r.addrs[0], 0xCCCCCCCCU);
    EXPECT_EQ(r.note, "boom");
    ASSERT_EQ(r.unknown.size(), 1U);
    EXPECT_EQ(r.unknown[0], 200);
    EXPECT_EQ(r.snap_start, 0x20001000U);
    ASSERT_EQ(r.snap.size(), 4U);
    EXPECT_EQ(le32(r.snap.data()), 0xDEADBEEFU);

    std::uint64_t v = 0;
    EXPECT_TRUE(find_register({rec.data(), rec.size()}, reg_m::lr, v));
    EXPECT_EQ(v, 0x08000A35U);
    EXPECT_FALSE(find_register({rec.data(), rec.size()}, reg_m::r4, v));
    std::uint32_t s = 0;
    EXPECT_TRUE(find_status({rec.data(), rec.size()}, fsr_m::cfsr, s));
    EXPECT_EQ(s, 0x02000000U);
}

TEST(CrashRecord, TlvIsAllOrNothingAndReserveHeldBack)
{
    std::uint8_t buf[64];
    record_writer w({buf, sizeof buf}, 13);
    ASSERT_TRUE(w.begin({}));
    // 64 - 4 (crc) - 13 (reserve) - 16 (header) - 3 (tlv header) = 28 bytes of value room.
    EXPECT_EQ(w.available(), 28U);
    std::uint8_t big[40]{};
    EXPECT_FALSE(w.add(tlv::note, big, 29));
    EXPECT_EQ(w.size(), k_header_size);
    EXPECT_TRUE(w.add(tlv::note, big, 28));
    EXPECT_EQ(w.available(), 0U);
    EXPECT_FALSE(w.add_nested(1, fault_kind::busfault, 0x1234));
    w.use_reserve();
    EXPECT_TRUE(w.add_nested(1, fault_kind::busfault, 0x1234));
    const bytes_view r = w.finish();
    EXPECT_EQ(r.size, 64U);
    recorder rr;
    ASSERT_EQ(parse(r, rr), status::ok);
    EXPECT_EQ(rr.nested_depth, 1);
    EXPECT_EQ(rr.nested_pc, 0x1234U);
}

TEST(CrashRecord, FinishCanBeRepeatedAfterMoreTlvs)
{
    std::uint8_t buf[128];
    record_writer w({buf, sizeof buf});
    ASSERT_TRUE(w.begin({}));
    const bytes_view a = w.finish();
    EXPECT_EQ(a.size, k_min_record);
    EXPECT_EQ(validate(a), status::ok);
    ASSERT_TRUE(w.add(tlv::note, "x", 1));
    const bytes_view b = w.finish();
    EXPECT_EQ(b.size, k_min_record + 4);
    EXPECT_EQ(validate(b), status::ok);
}

TEST(CrashRecord, OpenWithoutCommitIsInvisible)
{
    std::uint8_t buf[128];
    record_writer w({buf, sizeof buf});
    ASSERT_TRUE(w.begin({}));
    std::uint8_t* p = w.open(tlv::note, 10);
    ASSERT_NE(p, nullptr);
    std::memset(p, 'a', 10);
    const bytes_view r = w.finish(); // simulates a nested fault sealing mid-TLV
    EXPECT_EQ(r.size, k_min_record);
    EXPECT_EQ(validate(r), status::ok);
}

TEST(CrashRecord, WriterRejectsTinyOrMissingBuffer)
{
    std::uint8_t buf[k_min_record - 1];
    record_writer a({buf, sizeof buf});
    EXPECT_FALSE(a.begin({}));
    EXPECT_EQ(a.finish().size, 0U);
    record_writer b;
    EXPECT_FALSE(b.begin({}));
    EXPECT_EQ(b.open(tlv::note, 0), nullptr);
}

TEST(CrashRecord, RejectsMalformedHeaders)
{
    const auto good = sample_record();
    EXPECT_EQ(validate({nullptr, 100}), status::corrupt);
    for (std::size_t n = 0; n < good.size(); ++n)
    {
        EXPECT_EQ(validate({good.data(), n}), status::corrupt) << n;
    }
    auto b = good;
    b[0] = 'X';
    EXPECT_EQ(validate({b.data(), b.size()}), status::corrupt);
    b = good;
    b[4] = 2;
    EXPECT_EQ(validate({b.data(), b.size()}), status::unsupported);
    b = good;
    b[8] = 19; // length below minimum
    b[9] = 0;
    EXPECT_EQ(validate({b.data(), b.size()}), status::corrupt);
    b = good;
    b[20] ^= 1; // payload bit flip
    EXPECT_EQ(validate({b.data(), b.size()}), status::corrupt);
    b = good;
    b.push_back(0xAA); // trailing bytes past the declared length are ignored
    EXPECT_EQ(validate({b.data(), b.size()}), status::ok);
}

TEST(CrashRecord, RejectsMalformedTlvsEvenWithValidCrc)
{
    struct tcase
    {
        std::uint8_t type;
        std::uint16_t len;
        bool ok;
    };
    const tcase cases[] = {
        {1, 9, true},  {1, 10, false}, {2, 5, true},  {2, 4, false},  {3, 32, true}, {3, 33, false},
        {4, 17, true}, {4, 16, false}, {5, 4, true},  {5, 3, false},  {5, 36, true}, {5, 37, false},
        {6, 24, true}, {6, 25, false}, {7, 8, true},  {7, 7, false},  {8, 9, true},  {8, 8, false},
        {9, 10, true}, {9, 11, false}, {10, 4, true}, {10, 5, false}, {11, 0, true}, {99, 7, true},
    };
    for (const tcase& c : cases)
    {
        std::vector<std::uint8_t> b(16 + 3 + c.len + 4, 0);
        std::memcpy(b.data(), "CLCR", 4);
        b[4] = 1;
        b[8] = static_cast<std::uint8_t>(b.size());
        b[16] = c.type;
        b[17] = static_cast<std::uint8_t>(c.len);
        reseal(b);
        EXPECT_EQ(validate({b.data(), b.size()}) == status::ok, c.ok)
            << int(c.type) << "/" << c.len;
    }
    // TLV length running past the body, and a dangling partial TLV header.
    std::vector<std::uint8_t> b(16 + 3 + 4, 0);
    std::memcpy(b.data(), "CLCR", 4);
    b[4] = 1;
    b[8] = static_cast<std::uint8_t>(b.size());
    b[16] = 11;
    b[17] = 1;
    reseal(b);
    EXPECT_EQ(validate({b.data(), b.size()}), status::corrupt);
    std::vector<std::uint8_t> d(16 + 2 + 4, 0);
    std::memcpy(d.data(), "CLCR", 4);
    d[4] = 1;
    d[8] = static_cast<std::uint8_t>(d.size());
    reseal(d);
    EXPECT_EQ(validate({d.data(), d.size()}), status::corrupt);
}

TEST(CrashRecord, VisitorNotCalledForInvalidRecord)
{
    auto b = sample_record();
    b[b.size() - 1] ^= 0xFF;
    recorder r;
    EXPECT_EQ(parse({b.data(), b.size()}, r), status::corrupt);
    EXPECT_TRUE(r.regs.empty());
    EXPECT_EQ(r.h.sequence, 0U);
}

// Property test: random mutations of a valid record, re-sealed so the CRC passes, never make
// the parser read outside the buffer (ASan builds check this) and every value it delivers lies
// inside the input.
TEST(CrashRecord, RandomMutationsAreBounded)
{
    const auto good = sample_record();
    std::mt19937 rng(0xC1105EED);
    std::size_t accepted = 0;
    for (int iter = 0; iter < 20000; ++iter)
    {
        std::vector<std::uint8_t> b = good;
        const int edits = 1 + static_cast<int>(rng() % 6);
        for (int e = 0; e < edits; ++e)
        {
            b[16 + rng() % (b.size() - 20)] = static_cast<std::uint8_t>(rng());
        }
        if ((rng() & 1U) != 0)
        {
            reseal(b);
        }
        // Exact-size heap copy so out-of-bounds reads are detectable.
        std::vector<std::uint8_t> exact(b);
        recorder r;
        const status s = parse({exact.data(), exact.size()}, r);
        EXPECT_TRUE(s == status::ok || s == status::corrupt);
        if (s == status::ok)
        {
            ++accepted;
            EXPECT_LE(r.snap.size() + r.note.size(), exact.size());
        }
    }
    EXPECT_GT(accepted, 0U);
}

TEST(CrashRecord, RandomBytesNeverValidate)
{
    std::mt19937 rng(7);
    for (int iter = 0; iter < 5000; ++iter)
    {
        std::vector<std::uint8_t> b(rng() % 300);
        for (auto& x : b)
        {
            x = static_cast<std::uint8_t>(rng());
        }
        recorder r;
        EXPECT_NE(parse({b.data(), b.size()}, r), status::ok);
    }
}
