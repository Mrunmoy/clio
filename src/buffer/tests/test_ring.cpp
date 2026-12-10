// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/buffer/ring.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstring>
#include <deque>
#include <random>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using namespace clio;
using clio::buffer::mpsc_ring;
using clio::buffer::reservation;
using clio::buffer::ring_config;

static_assert(!std::is_copy_constructible_v<reservation> &&
                  !std::is_copy_assignable_v<reservation> &&
                  !std::is_move_assignable_v<reservation> &&
                  std::is_move_constructible_v<reservation>,
              "reservation must be move-constructible only");

namespace
{
struct alignas(8) arena
{
    std::uint8_t bytes[4096 + 64];
};

std::vector<std::uint8_t> payload(std::uint32_t seed, std::uint32_t len)
{
    std::vector<std::uint8_t> v(len);
    for (std::uint32_t i = 0; i < len; ++i)
    {
        v[i] = static_cast<std::uint8_t>(seed * 31U + i * 7U);
    }
    return v;
}
} // namespace

TEST(Ring, RejectsBadGeometry)
{
    arena a;
    mpsc_ring r;
    EXPECT_EQ(r.init(a.bytes, 100), status::invalid_argument);
    EXPECT_EQ(r.init(a.bytes + 1, 128), status::invalid_argument);
    EXPECT_EQ(r.init(a.bytes + 4, 128), status::invalid_argument);
    EXPECT_EQ(r.init(nullptr, 128), status::invalid_argument);
    EXPECT_EQ(r.init(a.bytes, 32), status::invalid_argument);
    EXPECT_EQ(r.init(a.bytes, 128, 128), status::invalid_argument);
    const critical_section bad_cs{nullptr, nullptr, nullptr};
    EXPECT_EQ(r.init(a.bytes, 128, ring_config{0U, &bad_cs}), status::invalid_argument);
    EXPECT_EQ(r.init(a.bytes, 128), status::ok);
}

TEST(Ring, UncommittedRecordInvisible)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 256), status::ok);
    auto res = r.reserve(10);
    ASSERT_TRUE(res);
    std::memset(res.data, 0x5A, 10);
    EXPECT_EQ(r.peek().data, nullptr);
    // A later committed record is still hidden behind the uncommitted one (ordering).
    ASSERT_EQ(r.write("abc", 3), status::ok);
    EXPECT_EQ(r.peek().data, nullptr);
    ASSERT_EQ(r.commit(res), status::ok);
    EXPECT_FALSE(res);
    auto v = r.peek();
    ASSERT_NE(v.data, nullptr);
    EXPECT_EQ(v.size, 10U);
    r.pop();
    v = r.peek();
    ASSERT_NE(v.data, nullptr);
    EXPECT_EQ(v.size, 3U);
    EXPECT_EQ(std::memcmp(v.data, "abc", 3), 0);
    r.pop();
    EXPECT_TRUE(r.empty());
}

TEST(Ring, AbortedRecordSkipped)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 256), status::ok);
    auto res = r.reserve(20);
    ASSERT_EQ(r.write("x", 1), status::ok);
    EXPECT_EQ(r.abort(res), status::ok);
    EXPECT_FALSE(res);
    auto v = r.peek();
    ASSERT_NE(v.data, nullptr);
    EXPECT_EQ(v.size, 1U);
    EXPECT_EQ(r.stats().aborted, 1U);
}

TEST(Ring, AbandonedProducerRecoveredAndLateCommitRejected)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 256), status::ok);
    auto stalled = r.reserve(16);
    ASSERT_EQ(r.write("next", 4), status::ok);
    EXPECT_EQ(r.peek().data, nullptr);
    EXPECT_TRUE(r.recover_stalled());
    auto v = r.peek();
    ASSERT_NE(v.data, nullptr);
    EXPECT_EQ(v.size, 4U);
    EXPECT_EQ(r.commit(stalled), status::no_space);
    EXPECT_FALSE(stalled);
    EXPECT_EQ(r.stats().abandoned, 1U);
    EXPECT_FALSE(r.recover_stalled());
}

TEST(Ring, DropNewestWhenFullAndCountsIt)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    int ok_count = 0;
    for (int i = 0; i < 20; ++i)
    {
        if (r.write("0123456789ABCDEF", 16) == status::ok)
        {
            ++ok_count;
        }
    }
    EXPECT_EQ(ok_count, 5); // 5 * 24 bytes = 120 <= 128
    EXPECT_EQ(r.stats().dropped_no_space, 15U);
    EXPECT_EQ(r.stats().committed, 5U);
}

TEST(Ring, PriorityReserveKeepsRoomForHighSeverity)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128, 40), status::ok);
    int low = 0;
    while (r.write("0123456789ABCDEF", 16, false) == status::ok)
    {
        ++low;
    }
    EXPECT_EQ(low, 3); // 3 * 24 = 72 <= 88 (128 - 40)
    EXPECT_EQ(r.write("0123456789ABCDEF", 16, true), status::ok);
    EXPECT_EQ(r.write("0123456789ABCDEF", 16, true), status::ok);
    EXPECT_EQ(r.write("0123456789ABCDEF", 16, true), status::no_space);
}

TEST(Ring, TooLargeRejected)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    EXPECT_FALSE(r.reserve(r.max_payload() + 1));
    auto res = r.reserve(r.max_payload());
    EXPECT_TRUE(res);
    EXPECT_EQ(r.abort(res), status::ok);
    EXPECT_EQ(r.stats().dropped_too_large, 1U);
}

TEST(Ring, MaxPayloadAlwaysFitsWhenEmpty)
{
    // Property: whatever the head offset, an empty ring accepts a max-size record.
    arena a;
    for (std::uint32_t skew = 1; skew <= 56; ++skew)
    {
        mpsc_ring r;
        ASSERT_EQ(r.init(a.bytes, 128), status::ok);
        std::vector<std::uint8_t> b(skew);
        ASSERT_EQ(r.write(b.data(), skew), status::ok);
        (void)r.peek();
        r.pop();
        ASSERT_TRUE(r.empty());
        auto res = r.reserve(r.max_payload());
        ASSERT_TRUE(res) << "skew " << skew;
        ASSERT_EQ(r.commit(res), status::ok);
    }
}

// Single-threaded randomized comparison against an independent queue model.
TEST(Ring, ModelCheckRandomOperations)
{
    for (std::uint32_t seed : {1U, 2U, 3U, 99U, 2026U})
    {
        arena a;
        mpsc_ring r;
        ASSERT_EQ(r.init(a.bytes, 512, 0), status::ok);
        std::mt19937 rng(seed);
        std::deque<std::vector<std::uint8_t>> model;
        std::uint32_t model_bytes = 0; // bytes accounted as the ring would (worst case w/o pad)
        std::uint32_t counter = 0;
        for (int op = 0; op < 200000; ++op)
        {
            if (rng() % 3 != 0)
            {
                std::uint32_t len = 1 + rng() % 120;
                auto p = payload(counter, len);
                status s = r.write(p.data(), len);
                if (s == status::ok)
                {
                    model.push_back(p);
                    ++counter;
                }
                else
                {
                    // A rejection is only allowed when the ring genuinely lacks room.
                    // pad < need, so used + 2 * need must exceed the capacity.
                    const std::uint32_t need =
                        clio::buffer::detail::align8(clio::buffer::detail::k_header_size + len);
                    ASSERT_GT(r.used_bytes() + 2U * need, 512U);
                }
            }
            else
            {
                auto v = r.peek();
                if (model.empty())
                {
                    ASSERT_EQ(v.data, nullptr);
                    continue;
                }
                ASSERT_NE(v.data, nullptr);
                ASSERT_EQ(v.size, model.front().size());
                ASSERT_EQ(std::memcmp(v.data, model.front().data(), v.size), 0);
                model.pop_front();
                r.pop();
            }
        }
        (void)model_bytes;
        ASSERT_FALSE(r.corrupt());
    }
}

// Multi-producer stress: payload integrity, per-producer order, exact accounting.
TEST(Ring, ConcurrentProducersIntegrityAndAccounting)
{
    constexpr int k_producers = 4;
    constexpr std::uint32_t k_per_producer = 200000;
    alignas(8) static std::uint8_t mem[1U << 14];
    mpsc_ring r;
    ASSERT_EQ(r.init(mem, sizeof mem), status::ok);
    std::atomic<std::uint32_t> attempted{0};
    std::atomic<std::uint32_t> rejected{0};
    std::atomic<int> done{0};
    auto producer = [&](std::uint32_t id)
    {
        std::mt19937 rng(id + 7);
        for (std::uint32_t seq = 0; seq < k_per_producer; ++seq)
        {
            std::uint32_t len = 12 + rng() % 100;
            auto res = r.reserve(len);
            attempted.fetch_add(1, std::memory_order_relaxed);
            if (!res)
            {
                rejected.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            std::memcpy(res.data, &id, 4);
            std::memcpy(res.data + 4, &seq, 4);
            std::memcpy(res.data + 8, &len, 4);
            for (std::uint32_t i = 12; i < len; ++i)
            {
                res.data[i] = static_cast<std::uint8_t>(id ^ seq ^ i);
            }
            ASSERT_EQ(r.commit(res), status::ok);
        }
        done.fetch_add(1);
    };
    std::vector<std::thread> threads;
    for (int i = 0; i < k_producers; ++i)
    {
        threads.emplace_back(producer, static_cast<std::uint32_t>(i));
    }
    std::uint64_t consumed = 0;
    std::int64_t last_seq[k_producers];
    std::fill(std::begin(last_seq), std::end(last_seq), -1);
    for (;;)
    {
        auto v = r.peek();
        if (v.data == nullptr)
        {
            if (done.load() == k_producers && r.empty())
            {
                break;
            }
            std::this_thread::yield();
            continue;
        }
        std::uint32_t id = 0, seq = 0, len = 0;
        std::memcpy(&id, v.data, 4);
        std::memcpy(&seq, v.data + 4, 4);
        std::memcpy(&len, v.data + 8, 4);
        ASSERT_LT(id, static_cast<std::uint32_t>(k_producers));
        ASSERT_EQ(len, v.size);
        ASSERT_GT(static_cast<std::int64_t>(seq), last_seq[id]);
        last_seq[id] = seq;
        for (std::uint32_t i = 12; i < len; ++i)
        {
            ASSERT_EQ(v.data[i], static_cast<std::uint8_t>(id ^ seq ^ i));
        }
        ++consumed;
        r.pop();
    }
    for (auto& t : threads)
    {
        t.join();
    }
    EXPECT_EQ(attempted.load(), k_producers * k_per_producer);
    EXPECT_EQ(consumed + rejected.load(), attempted.load());
    EXPECT_EQ(r.stats().committed, consumed);
    EXPECT_EQ(r.stats().dropped_no_space, rejected.load());
    EXPECT_FALSE(r.corrupt());
}

TEST(Ring, AbaLateCommitAndAbortRejectedAfterSlotReuse)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    // Reserve slot A at offset 0, stall it, recover and drain it.
    auto slot_a = r.reserve(16);
    ASSERT_TRUE(slot_a);
    ASSERT_EQ(slot_a.offset, 0U);
    EXPECT_TRUE(r.recover_stalled());
    EXPECT_EQ(r.peek().data, nullptr); // skips discarded slot A
    EXPECT_TRUE(r.empty());

    // Advance head around the ring so the next reservation lands at offset 0 in a new generation.
    while (true)
    {
        auto probe = r.reserve(16);
        ASSERT_TRUE(probe);
        if (probe.offset == 0U)
        {
            // This is slot B at offset 0, same size 16, new generation.
            ASSERT_NE(probe.gen, slot_a.gen);
            std::memcpy(probe.data, "BBBBBBBBBBBBBBBB", 16);
            // Late commit from stalled slot A must fail and must not touch slot B.
            EXPECT_EQ(r.commit(slot_a), status::no_space);
            EXPECT_FALSE(slot_a);
            EXPECT_EQ(r.peek().data, nullptr); // slot B is still uncommitted
            // Now legitimately commit slot B.
            ASSERT_EQ(r.commit(probe), status::ok);
            auto v = r.peek();
            ASSERT_NE(v.data, nullptr);
            EXPECT_EQ(v.size, 16U);
            EXPECT_EQ(std::memcmp(v.data, "BBBBBBBBBBBBBBBB", 16), 0);
            r.pop();
            break;
        }
        ASSERT_EQ(r.commit(probe), status::ok);
        ASSERT_NE(r.peek().data, nullptr);
        r.pop();
    }

    // Repeat the same check for late abort().
    auto slot_c = r.reserve(16);
    ASSERT_TRUE(slot_c);
    const std::uint32_t target_off = slot_c.offset;
    EXPECT_TRUE(r.recover_stalled());
    EXPECT_EQ(r.peek().data, nullptr);
    while (true)
    {
        auto probe = r.reserve(16);
        ASSERT_TRUE(probe);
        if (probe.offset == target_off)
        {
            ASSERT_NE(probe.gen, slot_c.gen);
            std::memcpy(probe.data, "CCCCCCCCCCCCCCCC", 16);
            EXPECT_EQ(r.abort(slot_c), status::no_space);
            EXPECT_FALSE(slot_c);
            EXPECT_EQ(r.stats().aborted, 0U);
            EXPECT_EQ(r.peek().data, nullptr);
            ASSERT_EQ(r.commit(probe), status::ok);
            auto v = r.peek();
            ASSERT_NE(v.data, nullptr);
            EXPECT_EQ(std::memcmp(v.data, "CCCCCCCCCCCCCCCC", 16), 0);
            r.pop();
            break;
        }
        ASSERT_EQ(r.commit(probe), status::ok);
        ASSERT_NE(r.peek().data, nullptr);
        r.pop();
    }
    EXPECT_TRUE(r.empty());
    EXPECT_FALSE(r.corrupt());
}

// Regression test for P0 stale reservation ABA across 127+ and 256+ wraps on a 64-byte ring
// with 12-byte records (previously wrapped the 5-bit generation after 32 wraps / 128 records).
TEST(Ring, AbaRejectedAcross127And256WrapsOn64ByteRing)
{
    for (const std::uint32_t min_wraps : {127U, 256U})
    {
        arena a;
        mpsc_ring r;
        ASSERT_EQ(r.init(a.bytes, 64), status::ok);

        // Retain an unconsumed stale handle at offset 0 by recovering it while stalled.
        auto stale_commit = r.reserve(12);
        ASSERT_TRUE(stale_commit);
        ASSERT_EQ(stale_commit.offset, 0U);
        ASSERT_TRUE(r.recover_stalled());
        EXPECT_EQ(r.peek().data, nullptr);
        ASSERT_TRUE(r.empty());

        std::uint32_t wraps = 0;
        std::uint32_t prev_off = 0;
        for (std::uint32_t cycle = 0;; ++cycle)
        {
            auto cur = r.reserve(12);
            ASSERT_TRUE(cur);
            if (cur.offset < prev_off)
            {
                ++wraps;
            }
            prev_off = cur.offset;

            if (wraps >= min_wraps && cur.offset == 0U)
            {
                ASSERT_NE(cur.gen, stale_commit.gen);
                std::memcpy(cur.data, "FRESH_RECORD", 12);
                // Stale handle must NOT publish `cur` prematurely!
                EXPECT_EQ(r.commit(stale_commit), status::no_space);
                EXPECT_FALSE(stale_commit);
                EXPECT_EQ(r.peek().data, nullptr);
                // `cur` still commits cleanly.
                ASSERT_EQ(r.commit(cur), status::ok);
                auto v = r.peek();
                ASSERT_NE(v.data, nullptr);
                ASSERT_EQ(v.size, 12U);
                EXPECT_EQ(std::memcmp(v.data, "FRESH_RECORD", 12), 0);
                r.pop();
                break;
            }
            std::memset(cur.data, static_cast<int>(cycle & 0xFFU), 12);
            ASSERT_EQ(r.commit(cur), status::ok);
            auto v = r.peek();
            ASSERT_NE(v.data, nullptr);
            r.pop();
        }
        EXPECT_TRUE(r.empty());
        EXPECT_FALSE(r.corrupt());
    }
}

TEST(Ring, ReservationMoveOnlyAndConsumedOnCommitOrAbort)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);

    // Move construction clears the source reservation.
    auto r1 = r.reserve(12);
    ASSERT_TRUE(r1);
    const std::uint8_t* ptr = r1.data;
    const std::uint64_t gen = r1.gen;
    reservation r2(std::move(r1));
    EXPECT_FALSE(r1);
    EXPECT_EQ(r1.data, nullptr);
    EXPECT_EQ(r1.size, 0U);
    EXPECT_EQ(r1.offset, 0U);
    EXPECT_EQ(r1.gen, 0U);
    EXPECT_EQ(r1.owner, nullptr);
    EXPECT_TRUE(r2);
    EXPECT_EQ(r2.data, ptr);
    EXPECT_EQ(r2.gen, gen);
    EXPECT_EQ(r2.owner, &r);
    std::memcpy(r2.data, "0123456789AB", 12);

    // Double commit and abort-after-commit are rejected cleanly.
    EXPECT_EQ(r.commit(r2), status::ok);
    EXPECT_FALSE(r2);
    EXPECT_EQ(r.commit(r2), status::invalid_argument);
    EXPECT_EQ(r.abort(r2), status::invalid_argument);
    EXPECT_EQ(r.stats().committed, 1U);
    EXPECT_EQ(r.stats().aborted, 0U);

    // Commit-after-abort and double abort are rejected cleanly.
    auto r4 = r.reserve(8);
    ASSERT_TRUE(r4);
    EXPECT_EQ(r.abort(r4), status::ok);
    EXPECT_FALSE(r4);
    EXPECT_EQ(r.abort(r4), status::invalid_argument);
    EXPECT_EQ(r.commit(r4), status::invalid_argument);
    EXPECT_EQ(r.stats().aborted, 1U);

    // Default-constructed empty reservation rejected.
    reservation empty_res;
    EXPECT_EQ(r.commit(empty_res), status::invalid_argument);
    EXPECT_EQ(r.abort(empty_res), status::invalid_argument);
}

TEST(Ring, CrossRingCommitAndAbortRejectedWithoutCorruptingEitherRing)
{
    arena a1;
    arena a2;
    mpsc_ring ring_a;
    mpsc_ring ring_b;
    ASSERT_EQ(ring_a.init(a1.bytes, 128), status::ok);
    ASSERT_EQ(ring_b.init(a2.bytes, 128), status::ok);

    auto r_from_a = ring_a.reserve(12);
    auto r_from_b = ring_b.reserve(12);
    ASSERT_TRUE(r_from_a);
    ASSERT_TRUE(r_from_b);
    std::memcpy(r_from_a.data, "RING_A_DATA!", 12);
    std::memcpy(r_from_b.data, "RING_B_DATA!", 12);

    // Cross-ring commit and abort must be rejected and leave both reservations intact.
    EXPECT_EQ(ring_b.commit(r_from_a), status::invalid_argument);
    EXPECT_EQ(ring_b.abort(r_from_a), status::invalid_argument);
    EXPECT_TRUE(r_from_a);
    EXPECT_EQ(ring_b.peek().data, nullptr);
    EXPECT_EQ(ring_b.stats().committed, 0U);
    EXPECT_EQ(ring_b.stats().aborted, 0U);

    // Both rings can still legitimately commit their own reservations.
    EXPECT_EQ(ring_a.commit(r_from_a), status::ok);
    EXPECT_EQ(ring_b.commit(r_from_b), status::ok);
    auto va = ring_a.peek();
    auto vb = ring_b.peek();
    ASSERT_NE(va.data, nullptr);
    ASSERT_NE(vb.data, nullptr);
    EXPECT_EQ(std::memcmp(va.data, "RING_A_DATA!", 12), 0);
    EXPECT_EQ(std::memcmp(vb.data, "RING_B_DATA!", 12), 0);
}

TEST(Ring, CriticalSectionGuardsReserve)
{
    struct cs_tracker
    {
        std::uint32_t enters = 0;
        std::uint32_t exits = 0;
        std::uint32_t last_exit_state = 0;
        bool inside = false;
    } tracker;

    auto enter_fn = [](void* ctx) noexcept -> std::uint32_t
    {
        auto* t = static_cast<cs_tracker*>(ctx);
        EXPECT_FALSE(t->inside);
        t->inside = true;
        ++t->enters;
        return 0xA500U + t->enters;
    };
    auto exit_fn = [](void* ctx, std::uint32_t state) noexcept
    {
        auto* t = static_cast<cs_tracker*>(ctx);
        EXPECT_TRUE(t->inside);
        t->inside = false;
        t->last_exit_state = state;
        ++t->exits;
    };

    const critical_section cs{enter_fn, exit_fn, &tracker};
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 64, ring_config{0U, &cs}), status::ok);

    // Successful reserve enters and exits once, passing the saved state back.
    auto r1 = r.reserve(20);
    ASSERT_TRUE(r1);
    EXPECT_EQ(tracker.enters, 1U);
    EXPECT_EQ(tracker.exits, 1U);
    EXPECT_EQ(tracker.last_exit_state, 0xA501U);
    EXPECT_FALSE(tracker.inside);

    // Fill the remaining capacity (32 + 32 = 64 <= 64).
    auto r2 = r.reserve(20);
    ASSERT_TRUE(r2);
    EXPECT_EQ(tracker.enters, 2U);
    EXPECT_EQ(tracker.exits, 2U);

    // Failed reserve (no space) must still exit the critical section cleanly.
    auto r3 = r.reserve(20);
    EXPECT_FALSE(r3);
    EXPECT_EQ(tracker.enters, 3U);
    EXPECT_EQ(tracker.exits, 3U);
    EXPECT_EQ(tracker.last_exit_state, 0xA503U);
    EXPECT_FALSE(tracker.inside);
    EXPECT_EQ(r.stats().dropped_no_space, 1U);

    ASSERT_EQ(r.commit(r1), status::ok);
    ASSERT_EQ(r.commit(r2), status::ok);
    ASSERT_NE(r.peek().data, nullptr);
    r.pop();
    ASSERT_NE(r.peek().data, nullptr);
    r.pop();
    EXPECT_TRUE(r.empty());
}

TEST(Ring, UninitializedAndZeroLengthReserveDoNotCountTooLarge)
{
    mpsc_ring uninit;
    EXPECT_EQ(uninit.max_payload(), 0U);
    EXPECT_FALSE(uninit.reserve(0));
    EXPECT_FALSE(uninit.reserve(16));
    EXPECT_EQ(uninit.stats().dropped_too_large, 0U);
    EXPECT_EQ(uninit.peek().data, nullptr);
    uninit.pop();
    EXPECT_FALSE(uninit.recover_stalled());
    uninit.recover_all();

    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    EXPECT_FALSE(r.reserve(0));
    EXPECT_EQ(r.stats().dropped_too_large, 0U);
}

TEST(Ring, PopGuardsPadAndCorruptHeader)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    // pop() on empty ring is a no-op.
    r.pop();
    EXPECT_TRUE(r.empty());

    // Create a padding slot at the end of the ring: write 56 bytes (header 8 + 56 = 64),
    // consume it, then write 32 bytes (header 8 + 32 = 40, reaching offset 104, leaving 24 bytes),
    // consume it, then write 40 bytes (needs 48 > 24 -> 24-byte pad at 104, record at 0..48).
    std::vector<std::uint8_t> d(56, 0x11);
    ASSERT_EQ(r.write(d.data(), 56), status::ok); // 64 bytes: [0..64)
    (void)r.peek();
    r.pop();
    ASSERT_EQ(r.write(d.data(), 32), status::ok); // 40 bytes: [64..104)
    (void)r.peek();
    r.pop();
    // Now m_consumer_tail = 104. Writing 40 bytes puts a k_pad slot at 104 and record at 0.
    ASSERT_EQ(r.write(d.data(), 40), status::ok);
    // Calling pop() before peek() hits the k_pad slot and must NOT pop it.
    const std::uint32_t used_before = r.used_bytes();
    r.pop();
    EXPECT_EQ(r.used_bytes(), used_before);
    // peek() skips the pad slot and returns the 40-byte record.
    auto v = r.peek();
    ASSERT_NE(v.data, nullptr);
    EXPECT_EQ(v.size, 40U);
    r.pop();
    EXPECT_TRUE(r.empty());

    // Corrupt a committed header's length so off + slot > m_cap, then call pop().
    ASSERT_EQ(r.write("hello", 5), status::ok);
    const std::uint64_t bad_hdr =
        clio::buffer::detail::make_header(clio::buffer::detail::k_committed, 1000U, 1ULL);
    // Record is at offset 48 (after 48-byte record at 0..48).
    std::memcpy(a.bytes + 48, &bad_hdr, sizeof bad_hdr);
    r.pop();
    EXPECT_TRUE(r.corrupt());
    EXPECT_EQ(r.peek().data, nullptr);
    EXPECT_FALSE(r.recover_stalled());
}

TEST(Ring, InitResetsCorruptAndStats)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    ASSERT_EQ(r.write("abc", 3), status::ok);
    EXPECT_FALSE(r.reserve(r.max_payload() + 1));
    auto res = r.reserve(8);
    ASSERT_TRUE(res);
    EXPECT_EQ(r.abort(res), status::ok);
    // Corrupt header at offset 0 to set m_corrupt.
    const std::uint64_t bad_hdr =
        clio::buffer::detail::make_header(clio::buffer::detail::k_committed, 500U, 1ULL);
    std::memcpy(a.bytes, &bad_hdr, sizeof bad_hdr);
    EXPECT_EQ(r.peek().data, nullptr);
    ASSERT_TRUE(r.corrupt());
    ASSERT_GT(r.stats().committed, 0U);
    ASSERT_GT(r.stats().dropped_too_large, 0U);
    ASSERT_GT(r.stats().aborted, 0U);

    // Re-init must reset m_corrupt and all stats counters.
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    EXPECT_FALSE(r.corrupt());
    auto s = r.stats();
    EXPECT_EQ(s.committed, 0U);
    EXPECT_EQ(s.dropped_no_space, 0U);
    EXPECT_EQ(s.dropped_too_large, 0U);
    EXPECT_EQ(s.aborted, 0U);
    EXPECT_EQ(s.abandoned, 0U);
    EXPECT_EQ(s.high_water, 0U);
}

TEST(Ring, RecoverAllHandlesEmptyStallWindowAndCorruptAndRejectsStaleHandle)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    auto stalled = r.reserve(16);
    ASSERT_TRUE(stalled);
    // Simulate a producer dying before writing the k_reserved header (k_empty stall window).
    const std::uint64_t zero = 0ULL;
    std::memcpy(a.bytes + stalled.offset, &zero, sizeof zero);
    EXPECT_FALSE(r.recover_stalled());
    EXPECT_EQ(r.peek().data, nullptr);

    // Quiescent recover_all() resets the ring and makes it usable again.
    r.recover_all();
    EXPECT_TRUE(r.empty());
    EXPECT_FALSE(r.corrupt());
    EXPECT_EQ(r.used_bytes(), 0U);
    EXPECT_EQ(r.stats().abandoned, 1U);

    // A new reservation at offset 0 after recover_all() has a strictly newer generation;
    // committing `stalled` must fail and not publish the new reservation.
    auto fresh = r.reserve(16);
    ASSERT_TRUE(fresh);
    ASSERT_EQ(fresh.offset, 0U);
    ASSERT_NE(fresh.gen, stalled.gen);
    EXPECT_EQ(r.commit(stalled), status::no_space);
    EXPECT_FALSE(stalled);
    EXPECT_EQ(r.peek().data, nullptr);

    std::memcpy(fresh.data, "0123456789ABCDEF", 16);
    ASSERT_EQ(r.commit(fresh), status::ok);
    auto v = r.peek();
    ASSERT_NE(v.data, nullptr);
    EXPECT_EQ(v.size, 16U);
    EXPECT_EQ(std::memcmp(v.data, "0123456789ABCDEF", 16), 0);
    r.pop();
    EXPECT_TRUE(r.empty());
}

// Deterministic adversarial regression test for the old split gen/meta TOCTOU window:
// Reuse the exact same slot offset and payload size exactly 256 generations later so the low 8
// bits of generation collide identically. The single 64-bit CAS must reject the stale handle.
TEST(Ring, Adversarial256GenLow8BitCollisionRejectedAtomically)
{
    arena a;
    mpsc_ring r;
    // 64-byte ring with 24-byte payloads (8-byte header + 24-byte payload = 32 bytes/slot):
    // exactly 2 slots per wrap (offset 0 and offset 32), so 256 generations lands back at offset 0.
    ASSERT_EQ(r.init(a.bytes, 64), status::ok);

    // 1. Late commit() collision test.
    auto stale_commit = r.reserve(24);
    ASSERT_TRUE(stale_commit);
    ASSERT_EQ(stale_commit.offset, 0U);
    ASSERT_TRUE(r.recover_stalled());
    EXPECT_EQ(r.peek().data, nullptr);
    ASSERT_TRUE(r.empty());

    for (std::uint32_t i = 0; i < 255U; ++i)
    {
        auto tmp = r.reserve(24);
        ASSERT_TRUE(tmp);
        std::memset(tmp.data, static_cast<int>(i & 0xFFU), 24);
        ASSERT_EQ(r.commit(tmp), status::ok);
        ASSERT_NE(r.peek().data, nullptr);
        r.pop();
    }

    auto live_after_256 = r.reserve(24);
    ASSERT_TRUE(live_after_256);
    ASSERT_EQ(live_after_256.offset, stale_commit.offset);
    ASSERT_EQ(live_after_256.size, stale_commit.size);
    ASSERT_EQ(live_after_256.gen, stale_commit.gen + 256ULL);
    ASSERT_EQ(live_after_256.gen & 0xFFULL, stale_commit.gen & 0xFFULL);

    std::memcpy(live_after_256.data, "LIVE_COMMIT_AFTER_256GEN", 24);
    EXPECT_EQ(r.commit(stale_commit), status::no_space);
    EXPECT_FALSE(stale_commit);
    EXPECT_EQ(r.peek().data, nullptr);

    ASSERT_EQ(r.commit(live_after_256), status::ok);
    auto v = r.peek();
    ASSERT_NE(v.data, nullptr);
    ASSERT_EQ(v.size, 24U);
    EXPECT_EQ(std::memcmp(v.data, "LIVE_COMMIT_AFTER_256GEN", 24), 0);
    r.pop();
    EXPECT_TRUE(r.empty());

    // 2. Late abort() collision test.
    auto stale_abort = r.reserve(24);
    ASSERT_TRUE(stale_abort);
    const std::uint32_t target_off = stale_abort.offset;
    ASSERT_TRUE(r.recover_stalled());
    EXPECT_EQ(r.peek().data, nullptr);
    ASSERT_TRUE(r.empty());

    for (std::uint32_t i = 0; i < 255U; ++i)
    {
        auto tmp = r.reserve(24);
        ASSERT_TRUE(tmp);
        std::memset(tmp.data, static_cast<int>(i & 0xFFU), 24);
        ASSERT_EQ(r.commit(tmp), status::ok);
        ASSERT_NE(r.peek().data, nullptr);
        r.pop();
    }

    auto live_abort_target = r.reserve(24);
    ASSERT_TRUE(live_abort_target);
    ASSERT_EQ(live_abort_target.offset, target_off);
    ASSERT_EQ(live_abort_target.size, stale_abort.size);
    ASSERT_EQ(live_abort_target.gen, stale_abort.gen + 256ULL);
    ASSERT_EQ(live_abort_target.gen & 0xFFULL, stale_abort.gen & 0xFFULL);

    std::memcpy(live_abort_target.data, "LIVE_ABORT_AFTER_256GEN!", 24);
    const std::uint32_t aborted_before = r.stats().aborted;
    EXPECT_EQ(r.abort(stale_abort), status::no_space);
    EXPECT_FALSE(stale_abort);
    EXPECT_EQ(r.stats().aborted, aborted_before);
    EXPECT_EQ(r.peek().data, nullptr);

    ASSERT_EQ(r.commit(live_abort_target), status::ok);
    v = r.peek();
    ASSERT_NE(v.data, nullptr);
    ASSERT_EQ(v.size, 24U);
    EXPECT_EQ(std::memcmp(v.data, "LIVE_ABORT_AFTER_256GEN!", 24), 0);
    r.pop();
    EXPECT_TRUE(r.empty());
    EXPECT_FALSE(r.corrupt());
}

TEST(Ring, StaleTokenRejectedAcrossInitAndRecoverAll)
{
    arena a;
    mpsc_ring r;
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);

    // Hold stale tokens across init() reinitialisation.
    auto stale_commit = r.reserve(16);
    ASSERT_TRUE(stale_commit);
    ASSERT_EQ(stale_commit.offset, 0U);

    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    auto fresh = r.reserve(16);
    ASSERT_TRUE(fresh);
    ASSERT_EQ(fresh.offset, 0U);
    EXPECT_GT(fresh.gen, stale_commit.gen);

    std::memcpy(fresh.data, "POST_INIT_COMMIT", 16);
    EXPECT_EQ(r.commit(stale_commit), status::no_space);
    EXPECT_FALSE(stale_commit);
    EXPECT_EQ(r.peek().data, nullptr);
    ASSERT_EQ(r.commit(fresh), status::ok);
    auto v = r.peek();
    ASSERT_NE(v.data, nullptr);
    EXPECT_EQ(std::memcmp(v.data, "POST_INIT_COMMIT", 16), 0);
    r.pop();

    // Stale abort() token across init() reinitialisation.
    auto stale_abort_init = r.reserve(16);
    ASSERT_TRUE(stale_abort_init);
    ASSERT_EQ(r.init(a.bytes, 128), status::ok);
    auto fresh2 = r.reserve(16);
    ASSERT_TRUE(fresh2);
    EXPECT_GT(fresh2.gen, stale_abort_init.gen);
    std::memcpy(fresh2.data, "POST_INIT_ABORT!", 16);
    EXPECT_EQ(r.abort(stale_abort_init), status::no_space);
    EXPECT_FALSE(stale_abort_init);
    EXPECT_EQ(r.stats().aborted, 0U);
    ASSERT_EQ(r.commit(fresh2), status::ok);
    v = r.peek();
    ASSERT_NE(v.data, nullptr);
    EXPECT_EQ(std::memcmp(v.data, "POST_INIT_ABORT!", 16), 0);
    r.pop();

    // Stale abort() token across recover_all().
    auto stale_abort_rec = r.reserve(16);
    ASSERT_TRUE(stale_abort_rec);
    r.recover_all();
    auto fresh3 = r.reserve(16);
    ASSERT_TRUE(fresh3);
    ASSERT_EQ(fresh3.offset, 0U);
    EXPECT_GT(fresh3.gen, stale_abort_rec.gen);
    std::memcpy(fresh3.data, "POST_RECOVER_ALL", 16);
    EXPECT_EQ(r.abort(stale_abort_rec), status::no_space);
    EXPECT_FALSE(stale_abort_rec);
    EXPECT_EQ(r.stats().aborted, 0U);
    ASSERT_EQ(r.commit(fresh3), status::ok);
    v = r.peek();
    ASSERT_NE(v.data, nullptr);
    EXPECT_EQ(std::memcmp(v.data, "POST_RECOVER_ALL", 16), 0);
    r.pop();
    EXPECT_TRUE(r.empty());
}

TEST(Ring, FortyBitGenerationRolloverSkipsZeroAndRoundTripsHeader)
{
    using namespace clio::buffer::detail;

    // 40-bit rollover: 0xFFFFFFFFFF -> 1 (never 0).
    std::atomic<std::uint64_t> counter{k_gen_mask - 1ULL};
    EXPECT_EQ(next_generation(counter), k_gen_mask - 1ULL);
    EXPECT_EQ(next_generation(counter), k_gen_mask);
    EXPECT_EQ(next_generation(counter), 1ULL);
    EXPECT_EQ(next_generation(counter), 2ULL);

    // 64-bit counter wraparound also skips 0 cleanly.
    std::atomic<std::uint64_t> counter64{0xFFFFFFFFFFFFFFFFULL};
    EXPECT_EQ(next_generation(counter64), k_gen_mask);
    EXPECT_EQ(next_generation(counter64), 1ULL);
    EXPECT_EQ(next_generation(counter64), 2ULL);

    // Verify 64-bit header packing round-trips at max 40-bit generation and max payload length.
    const std::uint64_t hdr = make_header(k_reserved, k_max_len, k_gen_mask, false);
    EXPECT_EQ(header_state(hdr), k_reserved);
    EXPECT_FALSE(header_is_pad(hdr));
    EXPECT_EQ(header_len(hdr), k_max_len);
    EXPECT_EQ(header_gen(hdr), k_gen_mask);

    const std::uint64_t pad_hdr = make_header(k_committed, k_max_len, 0ULL, true);
    EXPECT_EQ(header_state(pad_hdr), k_committed);
    EXPECT_TRUE(header_is_pad(pad_hdr));
    EXPECT_EQ(header_len(pad_hdr), k_max_len);
    EXPECT_EQ(header_gen(pad_hdr), 0ULL);
}

TEST(Ring, StaleHeadOvertakenByTailRetriesInsteadOfFalseDrop)
{
    // Simulate another producer advancing head and consumer advancing tail past our initial
    // observed head before compute() runs: h - t underflows > m_cap, compute() returns false,
    // and cas_reserve() must reload head and succeed rather than falsely reporting no_space.
    std::atomic<std::uint32_t> head{1000U};
    std::uint32_t tail = 1000U;
    std::uint32_t observed = 0;
    int calls = 0;
    const bool ok = clio::buffer::lock_free_sync::cas_reserve(
        head, observed,
        [&](std::uint32_t h, std::uint32_t& next) noexcept
        {
            ++calls;
            if (calls == 1)
            {
                // Another producer + consumer advance head and tail past h.
                head.store(1056U, std::memory_order_release);
                tail = 1056U;
            }
            const std::uint32_t used = h - tail;
            if (used > 4096U || used + 56U > 4096U)
            {
                return false;
            }
            next = h + 56U;
            return true;
        });
    EXPECT_TRUE(ok);
    EXPECT_EQ(calls, 2);
    EXPECT_EQ(observed, 1056U);
    EXPECT_EQ(head.load(std::memory_order_relaxed), 1112U);
}
