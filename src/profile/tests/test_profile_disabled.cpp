// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/core/config.hpp"
#undef CLIO_ENABLE_PROFILING
#define CLIO_ENABLE_PROFILING 0
#define CLIO_MODULE_NAME storage
#include "clio/profile.hpp"

#include <gtest/gtest.h>

TEST(ProfileDisabled, ScopeDeclaresNothing)
{
    CLIO_PROFILE_SCOPE("clio_off_profile_scope");
    CLIO_PROFILE_SCOPE("clio_off_profile_scope"); // no object, so no redeclaration
    CLIO_PROFILE_SCOPE_M(network, "x");
    static_assert(!CLIO_PROFILE_ENABLED(storage));
    SUCCEED();
}
