// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/profile/host_clock.hpp"
#include "clio/profile/profiler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <thread>

using namespace clio;

TEST(HostClock, MonotonicNanosecondsAndProfilesASleep)
{
    const clock_source c = profile::host::steady_clock_source(3);
    EXPECT_EQ(c.domain.id, 3);
    EXPECT_EQ(c.domain.kind, clock_kind::monotonic);
    EXPECT_EQ(c.domain.frequency_hz, 1000000000U);
    const auto a = c.now();
    const auto b = c.now();
    EXPECT_LE(a, b);
    profile::scope_entry t[2];
    profile::frame s[2];
    profile::profiler p;
    ASSERT_EQ(p.init(t, 2, s, 2, &c), status::ok);
    ASSERT_EQ(p.enter(5), status::ok);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    ASSERT_EQ(p.exit(), status::ok);
    profile::scope_entry e;
    ASSERT_EQ(p.find(5, e), status::ok);
    EXPECT_GE(e.inclusive, 2000000U);
}
