// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Profiler vs. a brute-force tick model. The model replays the same timeline one tick at a time:
// a tick inside an exclusion belongs to nobody; otherwise it is inclusive time of every scope
// with an open (measured) activation and exclusive time of the innermost one.

#include "clio/profile/profiler.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <random>
#include <set>
#include <vector>

using namespace clio;
using namespace clio::profile;

namespace
{
enum class ev_kind
{
    enter,
    exit,
    excl_begin,
    excl_end
};
struct ev
{
    ev_kind k;
    std::uint64_t t;
    std::uint32_t id;
};

struct model_scope
{
    std::uint64_t calls = 0;
    std::uint64_t inclusive = 0;
    std::uint64_t exclusive = 0;
    std::uint64_t max_inclusive = 0;
};

constexpr std::size_t k_depth = 5;

std::map<std::uint32_t, model_scope> brute_force(const std::vector<ev>& evs, std::uint64_t end)
{
    struct act
    {
        std::uint32_t id;
        bool measured;
        std::uint64_t incl;
    };
    std::map<std::uint32_t, model_scope> out;
    std::vector<act> stack;
    int excl = 0;
    std::size_t next = 0;
    for (std::uint64_t t = 0; t < end; ++t)
    {
        while (next < evs.size() && evs[next].t == t)
        {
            const ev& e = evs[next++];
            switch (e.k)
            {
                case ev_kind::enter:
                {
                    std::size_t measured = 0;
                    for (const auto& a : stack)
                    {
                        measured += a.measured ? 1U : 0U;
                    }
                    const bool m = measured < k_depth && (stack.empty() || stack.back().measured);
                    stack.push_back({e.id, m, 0});
                    break;
                }
                case ev_kind::exit:
                {
                    const act a = stack.back();
                    stack.pop_back();
                    if (a.measured)
                    {
                        auto& s = out[a.id];
                        ++s.calls;
                        s.max_inclusive = std::max(s.max_inclusive, a.incl);
                    }
                    break;
                }
                case ev_kind::excl_begin: ++excl; break;
                case ev_kind::excl_end: --excl; break;
            }
        }
        if (excl > 0)
        {
            continue;
        }
        std::set<std::uint32_t> open;
        const act* innermost = nullptr;
        for (auto& a : stack)
        {
            if (a.measured)
            {
                ++a.incl;
                open.insert(a.id);
                innermost = &a;
            }
        }
        for (auto id : open)
        {
            ++out[id].inclusive;
        }
        if (innermost != nullptr)
        {
            ++out[innermost->id].exclusive;
        }
    }
    return out;
}
} // namespace

TEST(ProfileProperty, MatchesBruteForceTickModel)
{
    std::mt19937 rng(424242);
    for (int round = 0; round < 300; ++round)
    {
        std::vector<ev> evs;
        std::uint64_t t = 0;
        int depth = 0;
        int excl = 0;
        const int steps = 20 + static_cast<int>(rng() % 120);
        for (int i = 0; i < steps; ++i)
        {
            t += rng() % 7; // equal timestamps allowed
            const unsigned r = rng() % 10;
            if (excl > 0)
            {
                // Inside an exclusion only nested exclusions happen (the owner is not running).
                if (r < 3 && excl < 3)
                {
                    evs.push_back({ev_kind::excl_begin, t, 0});
                    ++excl;
                }
                else
                {
                    evs.push_back({ev_kind::excl_end, t, 0});
                    --excl;
                }
            }
            else if (r < 4 && depth < 9)
            {
                evs.push_back({ev_kind::enter, t,
                               static_cast<std::uint32_t>(1 + rng() % 4)}); // recursion likely
                ++depth;
            }
            else if (r < 7 && depth > 0)
            {
                evs.push_back({ev_kind::exit, t, 0});
                --depth;
            }
            else if (r < 9)
            {
                evs.push_back({ev_kind::excl_begin, t, 0});
                ++excl;
            }
        }
        t += 1 + rng() % 5;
        while (excl-- > 0)
        {
            evs.push_back({ev_kind::excl_end, t, 0});
        }
        while (depth-- > 0)
        {
            t += rng() % 3;
            evs.push_back({ev_kind::exit, t, 0});
        }
        const std::uint64_t end = t + 1;

        scope_entry table[16];
        frame stack[k_depth];
        profiler p;
        ASSERT_EQ(p.init(table, 16, stack, k_depth), status::ok);
        for (const ev& e : evs)
        {
            switch (e.k)
            {
                case ev_kind::enter: (void)p.enter_at(e.id, e.t); break;
                case ev_kind::exit: ASSERT_EQ(p.exit_at(e.t), status::ok); break;
                case ev_kind::excl_begin: p.exclude_begin_at(e.t); break;
                case ev_kind::excl_end: p.exclude_end_at(e.t); break;
            }
        }
        EXPECT_EQ(p.depth(), 0U);
        const auto model = brute_force(evs, end);
        for (std::uint32_t id = 1; id <= 4; ++id)
        {
            scope_entry e;
            const auto it = model.find(id);
            if (it == model.end() || it->second.calls == 0)
            {
                EXPECT_NE(p.find(id, e) == status::ok && e.calls != 0, true);
                continue;
            }
            ASSERT_EQ(p.find(id, e), status::ok) << "round " << round;
            EXPECT_EQ(e.calls, it->second.calls) << "round " << round << " id " << id;
            EXPECT_EQ(e.inclusive, it->second.inclusive) << "round " << round << " id " << id;
            EXPECT_EQ(e.exclusive, it->second.exclusive) << "round " << round << " id " << id;
            EXPECT_EQ(e.max_inclusive, it->second.max_inclusive)
                << "round " << round << " id " << id;
        }
    }
}
