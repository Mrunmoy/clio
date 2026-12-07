// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Randomized property tests for span tracking, checked against an independent model.

#define CLIO_MODULE_NAME storage
#include "clio/trace.hpp"
#include "trace_test_util.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <thread>

using namespace clio;

namespace
{
std::uint32_t g_ctx = 0;
std::uint32_t ctx_fn(void*) noexcept
{
    return g_ctx;
}

thread_local std::uint32_t t_thread_ctx = 0;
std::uint32_t thread_ctx_fn(void*) noexcept
{
    return t_thread_ctx;
}

// Recursive driver for scopes: opens a scope, does random work, closes it.
void manual_op(int kind)
{
    switch (kind)
    {
        case 0: CLIO_TRACE_BEGIN("p0"); break;
        case 1: CLIO_TRACE_BEGIN("p1"); break;
        case 2: CLIO_TRACE_END("p0"); break;
        default: CLIO_TRACE_END("p1"); break;
    }
}
} // namespace

// Random interleaving of manual BEGIN/END over several contexts. Model: one stack of names per
// context; END pops only when the top name matches. Every emitted begin must name the model's
// parent; every emitted end must close the model's top.
TEST(TraceProperty, ManualSpansMatchStackModel)
{
    trace::reset();
    alignas(8) static std::uint8_t mem[1U << 20];
    buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
    log::logger lg;
    ASSERT_EQ(lg.init(ring), status::ok);
    trace::install(&lg);
    context_source cs{&ctx_fn, nullptr, nullptr, nullptr, nullptr};
    trace::set_context_source(&cs);

    std::mt19937 rng(12345);
    constexpr std::uint32_t k_contexts = 5;
    struct model_frame
    {
        int name;
        std::uint64_t id;
    };
    std::map<std::uint32_t, std::vector<model_frame>> model;
    std::uint32_t expected_unmatched = 0;
    std::uint32_t expected_overflow = 0;
    std::map<std::uint32_t, std::uint32_t> overflow_depth;

    for (int step = 0; step < 20000; ++step)
    {
        g_ctx = rng() % k_contexts;
        const int k = static_cast<int>(rng() % 4);
        auto& st = model[g_ctx];
        auto& ov = overflow_depth[g_ctx];
        manual_op(k);
        auto recs = clio_test::drain(ring);
        if (k < 2)
        {
            if (ov > 0 || st.size() >= CLIO_TRACE_MAX_DEPTH)
            {
                ++ov;
                ++expected_overflow;
                ASSERT_TRUE(recs.empty());
                continue;
            }
            ASSERT_EQ(recs.size(), 1U);
            EXPECT_EQ(recs[0].u(0), 1U);
            const std::uint64_t parent = st.empty() ? 0 : st.back().id;
            EXPECT_EQ(recs[0].u(2), parent);
            st.push_back({k, recs[0].u(1)});
        }
        else
        {
            const int name = k - 2;
            if (ov > 0)
            {
                --ov;
                ASSERT_TRUE(recs.empty());
                continue;
            }
            if (st.empty() || st.back().name != name)
            {
                ++expected_unmatched;
                ASSERT_TRUE(recs.empty());
                continue;
            }
            ASSERT_EQ(recs.size(), 1U);
            EXPECT_EQ(recs[0].u(0), 2U);
            EXPECT_EQ(recs[0].u(1), st.back().id);
            st.pop_back();
        }
        EXPECT_EQ(trace::open_depth(), st.size() + ov);
    }
    EXPECT_EQ(trace::stats().unmatched_end, expected_unmatched);
    EXPECT_EQ(trace::stats().depth_overflow, expected_overflow);
    EXPECT_EQ(trace::stats().context_overflow, 0U);
    trace::reset();
}

// Threads with distinct context ids open nested scopes concurrently. Every span id must be
// unique, each end must follow its begin, and each parent must be the span open in the same
// thread one level up.
TEST(TraceProperty, ConcurrentThreadsNestedScopes)
{
    trace::reset();
    constexpr std::uint32_t k_threads = 4;
    constexpr int k_iterations = 300;
    static_assert(k_threads <= CLIO_MAX_TRACE_CONTEXTS);
    alignas(8) static std::uint8_t mem[1U << 22];
    buffer::mpsc_ring ring;
    ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
    log::logger lg;
    context_source cs{&thread_ctx_fn, nullptr, nullptr, nullptr, nullptr};
    ASSERT_EQ(lg.init(ring, nullptr, &cs), status::ok);
    trace::install(&lg);
    trace::set_context_source(&cs);

    std::vector<std::thread> threads;
    for (std::uint32_t t = 0; t < k_threads; ++t)
    {
        threads.emplace_back(
            [t]
            {
                t_thread_ctx = t + 1;
                for (int i = 0; i < k_iterations; ++i)
                {
                    CLIO_TRACE_SCOPE("outer");
                    CLIO_TRACE_INSTANT("tid", t_thread_ctx);
                    {
                        CLIO_TRACE_SCOPE("inner");
                        CLIO_TRACE_INSTANT("tid", t_thread_ctx);
                    }
                }
            });
    }
    for (auto& th : threads)
    {
        th.join();
    }
    auto recs = clio_test::drain(ring);
    ASSERT_EQ(recs.size(), std::size_t{k_threads} * k_iterations * 6U);
    EXPECT_EQ(lg.stats().dropped, 0U);
    EXPECT_EQ(trace::stats().context_overflow, 0U);
    EXPECT_EQ(trace::stats().unmatched_end, 0U);

    // Records of one thread appear in that thread's program order; replay each thread's stack.
    std::map<std::uint32_t, std::vector<std::uint64_t>> stacks;
    for (const auto& r : recs)
    {
        ASSERT_TRUE(r.h.flags & wire::f_context);
        auto& st = stacks[r.opt.context];
        if (r.u(0) == 1)
        {
            EXPECT_EQ(r.u(2), st.empty() ? 0U : st.back());
            st.push_back(r.u(1));
        }
        else if (r.u(0) == 2)
        {
            ASSERT_FALSE(st.empty());
            EXPECT_EQ(r.u(1), st.back());
            st.pop_back();
        }
    }
    EXPECT_EQ(stacks.size(), k_threads);
    std::set<std::uint64_t> begun;
    std::set<std::uint64_t> ended;
    std::map<std::uint64_t, std::uint64_t> parent_of;
    for (const auto& r : recs)
    {
        if (r.u(0) == 1)
        {
            EXPECT_TRUE(begun.insert(r.u(1)).second) << "duplicate span id";
            parent_of[r.u(1)] = r.u(2);
        }
        else if (r.u(0) == 2)
        {
            EXPECT_TRUE(begun.count(r.u(1)) == 1) << "end before begin";
            EXPECT_TRUE(ended.insert(r.u(1)).second);
        }
    }
    EXPECT_EQ(begun.size(), std::size_t{k_threads} * k_iterations * 2U);
    EXPECT_EQ(begun, ended);
    std::size_t roots = 0;
    for (const auto& [id, parent] : parent_of)
    {
        if (parent == 0)
        {
            ++roots;
        }
        else
        {
            ASSERT_EQ(parent_of.count(parent), 1U);
            EXPECT_EQ(parent_of[parent], 0U); // inner's parent is an outer (a root)
        }
    }
    EXPECT_EQ(roots, std::size_t{k_threads} * k_iterations);
    trace::reset();
}
