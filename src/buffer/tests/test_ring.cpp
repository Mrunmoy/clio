// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/buffer/ring.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstring>
#include <deque>
#include <random>
#include <thread>
#include <vector>

using namespace clio;
using clio::buffer::mpsc_ring;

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
    EXPECT_EQ(r.init(nullptr, 128), status::invalid_argument);
    EXPECT_EQ(r.init(a.bytes, 32), status::invalid_argument);
    EXPECT_EQ(r.init(a.bytes, 128, 128), status::invalid_argument);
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
    r.abort(res);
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
    EXPECT_EQ(ok_count, 6); // 6 * 20 bytes = 120 <= 128
    EXPECT_EQ(r.stats().dropped_no_space, 14U);
    EXPECT_EQ(r.stats().committed, 6U);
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
    EXPECT_EQ(low, 4);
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
    EXPECT_TRUE(r.reserve(r.max_payload()));
    EXPECT_EQ(r.stats().dropped_too_large, 1U);
}

TEST(Ring, MaxPayloadAlwaysFitsWhenEmpty)
{
    // Property: whatever the head offset, an empty ring accepts a max-size record.
    arena a;
    for (std::uint32_t skew = 1; skew <= 60; ++skew)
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
                    const std::uint32_t need = (len + 7U) & ~3U;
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
    auto producer = [&](std::uint32_t id) {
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
