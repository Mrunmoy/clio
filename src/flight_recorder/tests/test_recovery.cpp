// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "fr_test_util.hpp"

#include <gtest/gtest.h>

using namespace fr_test;
using clio::bytes_view;
using clio::status;

namespace
{

std::vector<std::uint8_t> payload_of(std::uint32_t tag, std::size_t len)
{
    std::vector<std::uint8_t> v(len);
    for (std::size_t i = 0; i < len; ++i)
    {
        v[i] = static_cast<std::uint8_t>(tag ^ (i * 29U));
    }
    return v;
}

struct filled
{
    region_buffer region{fr::region_size(1000)};
    fr::recorder rec;
    std::vector<decoded> before;
};

void fill(filled& f, int n)
{
    fr::config cfg{};
    cfg.boot_id = 7;
    ASSERT_EQ(f.rec.format(f.region.bytes(), cfg), status::ok);
    for (int i = 0; i < n; ++i)
    {
        const auto p = payload_of(static_cast<std::uint32_t>(i), 5 + (i * 11) % 60);
        ASSERT_EQ(f.rec.append(bytes_view{p.data(), p.size()}), status::ok);
    }
    // Decode the live region as a reference (single-threaded, so a consistent view).
    f.before = decode(f.region.view()).records;
    ASSERT_FALSE(f.before.empty());
}

} // namespace

TEST(flight_recorder_recovery, reset_while_recording_is_frozen_and_kept)
{
    filled f;
    fill(f, 40);
    region_buffer after = f.region.copy();
    fr::recorder rec2;
    fr::attach_result ar{};
    ASSERT_EQ(rec2.attach(after.bytes(), &ar), status::ok);
    EXPECT_FALSE(ar.was_frozen);
    EXPECT_FALSE(ar.header_repaired);
    EXPECT_EQ(ar.reason, fr::trigger_reason::recovered);
    EXPECT_TRUE(rec2.frozen());
    const auto d = decode(after.view());
    EXPECT_EQ(d.records, f.before);
    EXPECT_EQ(d.info.boot_id, 7U);
    EXPECT_EQ(rec2.append(bytes_view{after.data(), 4}), status::disabled);

    // Explicit clear starts a new recording and discards the old records.
    ASSERT_EQ(rec2.clear(8), status::ok);
    EXPECT_FALSE(rec2.frozen());
    const auto cleared = decode(after.view());
    EXPECT_TRUE(cleared.records.empty());
    EXPECT_EQ(cleared.info.boot_id, 8U);
    EXPECT_NE(cleared.info.nonce, d.info.nonce);
}

TEST(flight_recorder_recovery, frozen_region_survives_reset_with_reason)
{
    filled f;
    fill(f, 25);
    f.rec.freeze_from_fault(0x11);
    region_buffer after = f.region.copy();
    fr::recorder rec2;
    fr::attach_result ar{};
    ASSERT_EQ(rec2.attach(after.bytes(), &ar), status::ok);
    EXPECT_TRUE(ar.was_frozen);
    EXPECT_EQ(ar.reason, fr::trigger_reason::fault);
    EXPECT_EQ(rec2.get_stats().trigger_code, 0x11U);
    EXPECT_EQ(decode(after.view()).records, f.before);
}

TEST(flight_recorder_recovery, corrupt_primary_header_restored_from_backup)
{
    filled f;
    fill(f, 30);
    region_buffer after = f.region.copy();
    after.data()[10] ^= 0x40; // capacity byte in the primary copy
    fr::recorder rec2;
    fr::attach_result ar{};
    ASSERT_EQ(rec2.attach(after.bytes(), &ar), status::ok);
    EXPECT_TRUE(ar.header_repaired);
    EXPECT_EQ(std::memcmp(after.data(), after.data() + 96, 96), 0);
    EXPECT_EQ(decode(after.view()).records, f.before);
}

TEST(flight_recorder_recovery, corrupt_backup_header_restored_from_primary)
{
    filled f;
    fill(f, 30);
    region_buffer after = f.region.copy();
    after.data()[96 + 10] ^= 0x40; // corrupt capacity byte in Copy B
    fr::recorder rec2;
    fr::attach_result ar{};
    ASSERT_EQ(rec2.attach(after.bytes(), &ar), status::ok);
    EXPECT_TRUE(ar.header_repaired);
    EXPECT_EQ(std::memcmp(after.data(), after.data() + 96, 96), 0);
    EXPECT_EQ(decode(after.view()).records, f.before);

    // Subsequent corruption of Copy A must now still recover from the repaired Copy B.
    after.data()[10] ^= 0x80;
    fr::recorder rec3;
    fr::attach_result ar3{};
    ASSERT_EQ(rec3.attach(after.bytes(), &ar3), status::ok);
    EXPECT_TRUE(ar3.header_repaired);
    EXPECT_EQ(std::memcmp(after.data(), after.data() + 96, 96), 0);
    EXPECT_EQ(decode(after.view()).records, f.before);
}

TEST(flight_recorder_recovery, both_headers_corrupt_is_reported_and_untouched)
{
    filled f;
    fill(f, 30);
    region_buffer after = f.region.copy();
    after.data()[20] ^= 1;
    after.data()[96 + 50] ^= 1;
    const region_buffer pristine = after.copy();
    fr::recorder rec2;
    EXPECT_EQ(rec2.attach(after.bytes()), status::corrupt);
    EXPECT_FALSE(rec2.attached());
    EXPECT_EQ(std::memcmp(after.data(), pristine.data(), after.size()), 0);
}

TEST(flight_recorder_recovery, unknown_contents_are_not_formatted_and_untouched)
{
    region_buffer r(fr::region_size(512));
    for (std::size_t i = 0; i < r.size(); ++i)
    {
        r.data()[i] = static_cast<std::uint8_t>(i * 13U + 1U);
    }
    const region_buffer pristine = r.copy();
    fr::recorder rec;
    EXPECT_EQ(rec.attach(r.bytes()), status::not_formatted);
    EXPECT_EQ(std::memcmp(r.data(), pristine.data(), r.size()), 0);
    region_buffer zero(fr::region_size(512));
    EXPECT_EQ(rec.attach(zero.bytes()), status::not_formatted);
}

TEST(flight_recorder_recovery, stale_write_position_and_sequence_do_not_matter)
{
    filled f;
    fill(f, 60); // wraps
    region_buffer after = f.region.copy();
    // Scribble the whole control block (write position, sequence, counters).
    for (std::size_t i = 192; i < 240; ++i)
    {
        after.data()[i] = static_cast<std::uint8_t>(0xA5U ^ i);
    }
    fr::recorder rec2;
    ASSERT_EQ(rec2.attach(after.bytes()), status::ok);
    EXPECT_TRUE(rec2.frozen());
    EXPECT_EQ(decode(after.view()).records, f.before);
}

TEST(flight_recorder_recovery, corrupted_record_is_skipped_and_counted)
{
    filled f;
    fill(f, 10);
    region_buffer after = f.region.copy();
    // Record 3 is at a known offset: sum of footprints of records 0..2.
    std::uint32_t off = 0;
    for (int i = 0; i < 3; ++i)
    {
        off += fr::record_footprint(5 + (i * 11) % 60);
    }
    after.data()[fr::k_data_offset + off + 16 + 2] ^= 0x08;
    const auto d = decode(after.view());
    EXPECT_EQ(d.summary.corrupt, 1U);
    ASSERT_EQ(d.records.size(), f.before.size() - 1U);
    for (const auto& r : d.records)
    {
        EXPECT_NE(r.sequence, 3U);
    }
    // Corrupting the length field must not make the scanner skip valid neighbours.
    region_buffer after2 = f.region.copy();
    after2.data()[fr::k_data_offset + off + 8] = 0xF0;
    const auto d2 = decode(after2.view());
    EXPECT_EQ(d2.records.size(), f.before.size() - 1U);
}

TEST(flight_recorder_recovery, interrupted_producers_are_excluded)
{
    region_buffer region(fr::region_size(2048));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);
    const auto p = payload_of(1, 40);
    ASSERT_EQ(rec.append(bytes_view{p.data(), p.size()}), status::ok);
    fr::reservation r1{};
    fr::reservation r2{};
    ASSERT_EQ(rec.reserve(40, r1), status::ok);
    ASSERT_EQ(rec.write(r1, p.data(), 20), status::ok); // preempted half-way
    ASSERT_EQ(rec.reserve(40, r2), status::ok);
    ASSERT_EQ(rec.write(r2, p.data(), 40), status::ok); // complete but not committed
    ASSERT_EQ(rec.append(bytes_view{p.data(), p.size()}), status::ok);
    EXPECT_EQ(rec.get_stats().in_flight, 2U);

    rec.freeze_from_fault(3);
    // A producer resuming after the freeze cannot commit.
    EXPECT_EQ(rec.commit(r2), status::disabled);

    region_buffer after = region.copy();
    fr::recorder rec2;
    fr::attach_result ar{};
    ASSERT_EQ(rec2.attach(after.bytes(), &ar), status::ok);
    EXPECT_EQ(ar.in_flight_at_reset, 1U); // r1 never returned
    EXPECT_EQ(rec2.get_stats().in_flight, 0U);
    const auto d = decode(after.view());
    ASSERT_EQ(d.records.size(), 2U);
    EXPECT_EQ(d.records[0].sequence, 0U);
    EXPECT_EQ(d.records[1].sequence, 3U);
    EXPECT_EQ(d.summary.uncommitted, 2U);
    EXPECT_EQ(rec2.get_stats().failed_commits, 1U);
}

TEST(flight_recorder_recovery, uncommitted_write_cannot_commit_partial)
{
    region_buffer region(fr::region_size(512));
    fr::recorder rec;
    ASSERT_EQ(rec.format(region.bytes(), fr::config{}), status::ok);
    fr::reservation r{};
    ASSERT_EQ(rec.reserve(10, r), status::ok);
    const std::uint8_t b[4] = {1, 2, 3, 4};
    ASSERT_EQ(rec.write(r, b, 4), status::ok);
    EXPECT_EQ(rec.write(r, b, 7), status::invalid_argument);
    EXPECT_EQ(rec.commit(r), status::invalid_argument);
    EXPECT_EQ(rec.get_stats().in_flight, 0U);
    (void)rec.freeze();
    const auto d = decode(region.view());
    EXPECT_TRUE(d.records.empty());
    EXPECT_EQ(d.summary.uncommitted, 1U);
}

TEST(flight_recorder_recovery, records_from_another_region_instance_do_not_validate)
{
    // A region re-formatted in place gets a new CRC seed, so stale records (if any byte image
    // survived) are not accepted.
    filled f;
    fill(f, 10);
    region_buffer stale = f.region.copy();
    fr::recorder rec2;
    ASSERT_EQ(rec2.attach(stale.bytes()), status::ok);
    const auto old_data =
        std::vector<std::uint8_t>(stale.data() + fr::k_data_offset, stale.data() + stale.size());
    ASSERT_EQ(rec2.clear(9), status::ok);
    std::memcpy(stale.data() + fr::k_data_offset, old_data.data(), old_data.size());
    const auto d = decode(stale.view());
    EXPECT_TRUE(d.records.empty());
    EXPECT_EQ(d.summary.corrupt, f.before.size());
}
