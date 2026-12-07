// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Tracing compiled out for this translation unit (CLIO_ENABLE_TRACING=0): every macro must
// expand to ((void)0) without evaluating its arguments or declaring an object.

#include "clio/core/config.hpp"
#undef CLIO_ENABLE_TRACING
#define CLIO_ENABLE_TRACING 0
#define CLIO_MODULE_NAME storage
#include "clio/trace.hpp"

#include <gtest/gtest.h>

namespace
{
int g_disabled_evaluations = 0;
[[maybe_unused]] int count()
{
    return ++g_disabled_evaluations;
}
} // namespace

TEST(TraceDisabled, MacrosDoNotEvaluateArguments)
{
    CLIO_TRACE_SCOPE("a");
    CLIO_TRACE_SCOPE("a"); // no object is declared, so no redeclaration
    CLIO_TRACE_BEGIN("b");
    CLIO_TRACE_END("b");
    CLIO_TRACE_INSTANT("c", count(), count());
    CLIO_TRACE_COUNTER("d", count());
    CLIO_TRACE_ASYNC_BEGIN("e", count());
    CLIO_TRACE_ASYNC_END("e", count());
    CLIO_TRACE_INSTANT_M(storage, "f", count());
    EXPECT_EQ(g_disabled_evaluations, 0);
    static_assert(!CLIO_TRACE_ENABLED(storage));
}

TEST(TraceDisabled, MacrosAreExpressionsUsableInUnbracedIf)
{
    bool flag = true;
    if (flag)
        CLIO_TRACE_INSTANT("x", count());
    else
        CLIO_TRACE_COUNTER("y", count());
    EXPECT_EQ(g_disabled_evaluations, 0);
}
