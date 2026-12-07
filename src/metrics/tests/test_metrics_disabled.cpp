// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Metrics compiled out for this translation unit: descriptors are empty and update macros do not
// evaluate their arguments.

#include "clio/core/config.hpp"
#undef CLIO_ENABLE_METRICS
#define CLIO_ENABLE_METRICS 0
#define CLIO_MODULE_NAME storage
#include "clio/metrics.hpp"

#include <gtest/gtest.h>

namespace
{
int g_evals = 0;
[[maybe_unused]] int bump()
{
    return ++g_evals;
}
CLIO_METRIC_COUNTER(g_off_counter, "clio_off_metric_name", "x");
} // namespace

TEST(MetricsDisabled, EmptyDescriptorAndNoEvaluation)
{
    static_assert(!CLIO_METRICS_ENABLED(storage));
    static_assert(g_off_counter.name == nullptr);
    static_assert(g_off_counter.id == 0);
    clio::metrics::metric_slot slots[1];
    clio::metrics::registry reg;
    ASSERT_EQ(reg.init(slots, 1), clio::status::ok);
    clio::metrics::counter c;
    EXPECT_EQ(reg.add(g_off_counter, c), clio::status::disabled);
    CLIO_METRIC_ADD(c, bump());
    CLIO_METRIC_INC(c);
    CLIO_METRIC_SET(c, bump());
    CLIO_METRIC_RECORD(c, bump());
    EXPECT_EQ(g_evals, 0);
    EXPECT_EQ(reg.size(), 0U);
}
