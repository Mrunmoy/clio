// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/crash/record.hpp"
#include "clio/crash/store.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstring>
#include <set>
#include <thread>
#include <vector>

using namespace clio;
using namespace clio::crash;

namespace
{
struct StoreTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[2048];
    emergency_store store;

    void SetUp() override
    {
        std::memset(mem, 0xA5, sizeof mem); // power-on garbage
    }

    status attach(std::uint8_t cores, std::uint8_t per_core, boot_scan* scan = nullptr)
    {
        store_config c;
        c.retained = {mem, sizeof mem};
        c.cores = cores;
        c.slots_per_core = per_core;
        return store.attach(c, scan);
    }

    std::size_t capture(std::uint8_t core, std::uint32_t note_byte = 'n')
    {
        std::size_t slot = 99;
        EXPECT_EQ(store.claim(core, slot), status::ok);
        record_writer w(store.buffer(slot));
        record_header h;
        h.core = core;
        h.sequence = store.next_sequence();
        w.begin(h);
        const auto b = static_cast<std::uint8_t>(note_byte);
        w.add(tlv::note, &b, 1);
        EXPECT_EQ(store.publish(slot, w.finish().size), status::ok);
        return slot;
    }
};
} // namespace

TEST_F(StoreTest, AttachFormatsGarbage)
{
    boot_scan s;
    ASSERT_EQ(attach(2, 2, &s), status::ok);
    EXPECT_EQ(store.slot_count(), 4U);
    EXPECT_EQ(s.invalid, 4);
    EXPECT_EQ(s.captured + s.persisted + s.interrupted, 0);
    for (std::size_t i = 0; i < 4; ++i)
    {
        EXPECT_EQ(store.state(i), slot_state::empty);
        bytes_view v;
        EXPECT_EQ(store.read(i, v), status::not_found);
    }
    EXPECT_EQ(store.slot_capacity(), 2048U / 4U - emergency_store::k_slot_header);
}

TEST_F(StoreTest, RejectsBadConfig)
{
    store_config c;
    c.retained = {mem + 1, sizeof mem - 1};
    EXPECT_EQ(store.attach(c), status::invalid_argument);
    c.retained = {mem, 64};
    EXPECT_EQ(store.attach(c), status::invalid_argument);
    c.retained = {mem, sizeof mem};
    c.cores = 0;
    EXPECT_EQ(store.attach(c), status::invalid_argument);
    c.cores = emergency_store::k_max_cores + 1;
    EXPECT_EQ(store.attach(c), status::invalid_argument);
    c.cores = 1;
    c.slots_per_core = 0;
    EXPECT_EQ(store.attach(c), status::invalid_argument);
    EXPECT_FALSE(store.attached());
    std::size_t slot;
    EXPECT_EQ(store.claim(0, slot), status::invalid_argument);
}

TEST_F(StoreTest, LifecycleAndRetentionAcrossReset)
{
    ASSERT_EQ(attach(1, 2), status::ok);
    const std::size_t a = capture(0);
    EXPECT_EQ(store.state(a), slot_state::captured);
    bytes_view v;
    ASSERT_EQ(store.read(a, v), status::ok);
    record_header h;
    ASSERT_EQ(validate(v, &h), status::ok);
    EXPECT_EQ(h.sequence, 1U);

    // Warm reset: a new store object over the same memory keeps the record and continues the
    // sequence after it.
    emergency_store after;
    store_config c;
    c.retained = {mem, sizeof mem};
    c.slots_per_core = 2;
    boot_scan s;
    ASSERT_EQ(after.attach(c, &s), status::ok);
    EXPECT_EQ(s.captured, 1);
    EXPECT_EQ(s.invalid, 0);
    EXPECT_EQ(after.state(a), slot_state::captured);
    EXPECT_EQ(after.next_sequence(), 2U);

    EXPECT_EQ(after.mark_persisted(a), status::ok);
    EXPECT_EQ(after.state(a), slot_state::persisted);
    EXPECT_EQ(after.mark_persisted(a), status::ok);
    ASSERT_EQ(after.read(a, v), status::ok);
    EXPECT_EQ(after.clear(a), status::ok);
    EXPECT_EQ(after.state(a), slot_state::empty);
    EXPECT_EQ(after.clear(a), status::ok);
    EXPECT_EQ(after.mark_persisted(a), status::busy);
}

TEST_F(StoreTest, InterruptedAndCorruptSlotsDiscardedAtBoot)
{
    ASSERT_EQ(attach(1, 3), status::ok);
    const std::size_t a = capture(0);
    const std::size_t b = capture(0);
    std::size_t c = 0;
    ASSERT_EQ(store.claim(0, c), status::ok); // reset strikes during this capture
    // Flip one byte inside record b.
    mutable_bytes bb = store.buffer(b);
    bb.data[17] ^= 0x40;

    emergency_store after;
    boot_scan s;
    store_config cfg;
    cfg.retained = {mem, sizeof mem};
    cfg.slots_per_core = 3;
    ASSERT_EQ(after.attach(cfg, &s), status::ok);
    EXPECT_EQ(s.captured, 1);
    EXPECT_EQ(s.invalid, 1);
    EXPECT_EQ(s.interrupted, 1);
    EXPECT_EQ(after.state(a), slot_state::captured);
    EXPECT_EQ(after.state(b), slot_state::empty);
    EXPECT_EQ(after.state(c), slot_state::empty);
}

TEST_F(StoreTest, LayoutChangeInvalidatesSlots)
{
    ASSERT_EQ(attach(1, 2), status::ok);
    capture(0);
    boot_scan s;
    ASSERT_EQ(attach(1, 4, &s), status::ok); // different slot capacity
    EXPECT_EQ(s.captured, 0);
    EXPECT_GE(s.invalid, 1);
}

TEST_F(StoreTest, NeverOverwritesUnpersistedAndReusesOldestPersisted)
{
    ASSERT_EQ(attach(1, 2), status::ok);
    const std::size_t a = capture(0, 'a');
    const std::size_t b = capture(0, 'b');
    std::size_t slot;
    EXPECT_EQ(store.claim(0, slot), status::no_space);
    ASSERT_EQ(store.mark_persisted(b), status::ok);
    ASSERT_EQ(store.mark_persisted(a), status::ok);
    ASSERT_EQ(store.claim(0, slot), status::ok);
    EXPECT_EQ(slot, a); // a has the lower sequence number
    EXPECT_EQ(store.state(a), slot_state::capturing);
    EXPECT_EQ(store.clear(a), status::busy);
    EXPECT_EQ(store.mark_persisted(a), status::busy);
}

TEST_F(StoreTest, CoresUseDisjointSlots)
{
    ASSERT_EQ(attach(2, 1), status::ok);
    const std::size_t s0 = capture(0);
    const std::size_t s1 = capture(1);
    EXPECT_NE(s0, s1);
    std::size_t slot;
    EXPECT_EQ(store.claim(0, slot), status::no_space);
    EXPECT_EQ(store.claim(2, slot), status::invalid_argument);
}

TEST_F(StoreTest, PublishChecksStateAndLength)
{
    ASSERT_EQ(attach(1, 1), status::ok);
    EXPECT_EQ(store.publish(0, 10), status::busy); // not claimed
    std::size_t slot;
    ASSERT_EQ(store.claim(0, slot), status::ok);
    EXPECT_EQ(store.publish(slot, store.slot_capacity() + 1), status::invalid_argument);
    EXPECT_EQ(store.publish(5, 10), status::invalid_argument);
    // A published record with a bad CRC is reported by read().
    EXPECT_EQ(store.publish(slot, 30), status::ok);
    bytes_view v;
    EXPECT_EQ(store.read(slot, v), status::corrupt);
}

// Many threads standing in for exceptions on the same core race to claim its slots. Each slot
// must be handed out exactly once per round.
TEST_F(StoreTest, ConcurrentClaimIsExclusive)
{
    constexpr int k_threads = 8;
    constexpr std::uint8_t k_slots = 3;
    ASSERT_EQ(attach(2, k_slots), status::ok);
    for (int round = 0; round < 300; ++round)
    {
        std::atomic<int> go{0};
        std::vector<std::size_t> got(k_threads, SIZE_MAX);
        std::vector<std::thread> ts;
        for (int t = 0; t < k_threads; ++t)
        {
            ts.emplace_back(
                [&, t]
                {
                    while (go.load() == 0)
                    {
                    }
                    std::size_t slot;
                    if (store.claim(static_cast<std::uint8_t>(t & 1), slot) == status::ok)
                    {
                        got[static_cast<std::size_t>(t)] = slot;
                    }
                });
        }
        go.store(1);
        for (auto& th : ts)
        {
            th.join();
        }
        std::set<std::size_t> core0, core1;
        for (int t = 0; t < k_threads; ++t)
        {
            const std::size_t s = got[static_cast<std::size_t>(t)];
            if (s == SIZE_MAX)
            {
                continue;
            }
            auto& set = (t & 1) != 0 ? core1 : core0;
            EXPECT_TRUE(set.insert(s).second) << "slot " << s << " claimed twice";
            EXPECT_EQ(s / k_slots, static_cast<std::size_t>(t & 1));
        }
        EXPECT_EQ(core0.size(), k_slots);
        EXPECT_EQ(core1.size(), k_slots);
        for (std::size_t s = 0; s < store.slot_count(); ++s)
        {
            ASSERT_EQ(store.publish(s, k_min_record), status::ok);
            ASSERT_EQ(store.clear(s), status::ok);
        }
    }
}

// Claim/persist/clear from concurrent threads never leaves a slot in an unknown state.
TEST_F(StoreTest, ConcurrentLifecycleStress)
{
    ASSERT_EQ(attach(1, 4), status::ok);
    std::atomic<bool> stop{false};
    std::atomic<int> captures{0};
    auto producer = [&]
    {
        for (int i = 0; i < 2000; ++i)
        {
            std::size_t slot;
            if (store.claim(0, slot) != status::ok)
            {
                continue;
            }
            record_writer w(store.buffer(slot));
            w.begin({});
            EXPECT_EQ(store.publish(slot, w.finish().size), status::ok);
            captures.fetch_add(1);
        }
    };
    auto consumer = [&]
    {
        while (!stop.load())
        {
            for (std::size_t s = 0; s < store.slot_count(); ++s)
            {
                bytes_view v;
                if (store.read(s, v) == status::ok)
                {
                    (void)store.mark_persisted(s);
                }
                if (store.state(s) == slot_state::persisted)
                {
                    (void)store.clear(s);
                }
            }
        }
    };
    std::thread c(consumer);
    std::thread p1(producer), p2(producer);
    p1.join();
    p2.join();
    stop.store(true);
    c.join();
    EXPECT_GT(captures.load(), 0);
    for (std::size_t s = 0; s < store.slot_count(); ++s)
    {
        const slot_state st = store.state(s);
        EXPECT_TRUE(st == slot_state::empty || st == slot_state::captured ||
                    st == slot_state::persisted);
    }
}
