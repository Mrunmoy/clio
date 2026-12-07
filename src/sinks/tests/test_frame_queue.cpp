// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/sinks/frame_queue.hpp"

#include <gtest/gtest.h>

#include <deque>
#include <random>
#include <vector>

using namespace clio;
using clio::sinks::frame_queue;

TEST(FrameQueue, RejectsBadInit)
{
    frame_queue q;
    std::uint8_t m[2];
    EXPECT_EQ(q.init(nullptr, 10), status::invalid_argument);
    EXPECT_EQ(q.init(m, 2), status::invalid_argument);
}

TEST(FrameQueue, PushIsAllOrNothing)
{
    std::uint8_t mem[10];
    frame_queue q;
    ASSERT_EQ(q.init(mem, sizeof mem), status::ok);
    const std::uint8_t a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    EXPECT_TRUE(q.push(a, 8));
    EXPECT_FALSE(q.push(a, 1));
    EXPECT_EQ(q.used_bytes(), 10U);
    std::uint8_t out[16];
    EXPECT_EQ(q.read(out, sizeof out), 8U);
    EXPECT_TRUE(q.empty());
    EXPECT_FALSE(q.push(a, 0));
}

// Model-based randomized test: the queue must behave like a deque of byte strings for any
// interleaving of pushes, partial takes and drops, in both storage modes.
class FrameQueueModel : public ::testing::TestWithParam<bool>
{
};

TEST_P(FrameQueueModel, MatchesDequeModel)
{
    const bool contiguous = GetParam();
    std::mt19937 rng(1234);
    for (std::size_t cap : {7U, 31U, 64U, 97U})
    {
        std::vector<std::uint8_t> mem(cap);
        frame_queue q;
        ASSERT_EQ(q.init(mem.data(), cap, contiguous), status::ok);
        std::deque<std::vector<std::uint8_t>> model;
        std::size_t front_taken = 0;
        std::uint8_t next = 1;
        for (int step = 0; step < 20000; ++step)
        {
            const int op = static_cast<int>(rng() % 4);
            if (op == 0)
            {
                std::vector<std::uint8_t> f(1 + rng() % (cap / 2 + 1));
                for (auto& b : f)
                {
                    b = next++;
                }
                if (q.push(f.data(), f.size()))
                {
                    model.push_back(f);
                }
                else
                {
                    // A refused push must be explained by lack of room.
                    std::size_t used = 0;
                    for (auto& m : model)
                    {
                        used += m.size() + 2;
                    }
                    if (!contiguous)
                    {
                        EXPECT_GT(f.size() + 2 + used, cap);
                    }
                }
            }
            else if (op == 1 || op == 2)
            {
                const bytes_view v = q.front();
                if (model.empty())
                {
                    EXPECT_EQ(v.size, 0U);
                    continue;
                }
                const auto& f = model.front();
                ASSERT_GT(v.size, 0U);
                ASSERT_LE(front_taken + v.size, f.size());
                if (contiguous)
                {
                    EXPECT_EQ(front_taken + v.size, f.size());
                }
                for (std::size_t i = 0; i < v.size; ++i)
                {
                    ASSERT_EQ(v.data[i], f[front_taken + i]);
                }
                const std::size_t take = 1 + rng() % v.size;
                q.advance(take);
                front_taken += take;
                if (front_taken == f.size())
                {
                    model.pop_front();
                    front_taken = 0;
                }
                EXPECT_EQ(q.front_partial(), front_taken != 0);
            }
            else
            {
                EXPECT_EQ(q.drop_front(), !model.empty());
                if (!model.empty())
                {
                    model.pop_front();
                    front_taken = 0;
                }
            }
            ASSERT_EQ(q.frames(), model.size());
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Modes, FrameQueueModel, ::testing::Values(false, true));

TEST(FrameQueueUnread, ExactAcrossContiguousTailSkipAndDrop)
{
    std::uint8_t mem[20];
    frame_queue q;
    ASSERT_EQ(q.init(mem, sizeof mem, /*contiguous=*/true), status::ok);
    const std::uint8_t a[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    const std::uint8_t b[8] = {11, 12, 13, 14, 15, 16, 17, 18};
    ASSERT_TRUE(q.push(a, sizeof a)); // uses 12 bytes (wr=12, tail=8)
    EXPECT_EQ(q.unread_bytes(), 10U);
    q.advance(4); // partial advance
    EXPECT_EQ(q.unread_bytes(), 6U);
    ASSERT_TRUE(q.drop_front()); // drops remaining 6 bytes
    EXPECT_EQ(q.unread_bytes(), 0U);
    // Next push needs 10 bytes > tail (8), so contiguous mode skips 8 tail bytes and wraps to 0.
    ASSERT_TRUE(q.push(b, sizeof b));
    EXPECT_EQ(q.unread_bytes(), 8U); // must NOT include the 8 skipped tail bytes
    q.advance(3);
    EXPECT_EQ(q.unread_bytes(), 5U);
    q.advance(5);
    EXPECT_EQ(q.unread_bytes(), 0U);
}
