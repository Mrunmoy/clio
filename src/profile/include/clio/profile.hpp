// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Profiling instrumentation.
//
//   #include <clio/profile.hpp>
//
//   void filter_block()
//   {
//       CLIO_PROFILE_SCOPE("filter_block");
//       ...
//   }
//
// The scope is measured in the profiler of the calling context, found through the resolver
// installed with clio::profile::set_resolver() (for example one profiler per task, stored in
// the TCB) or the single profiler installed with clio::profile::install(). Without a profiler,
// or with profiling disabled at runtime (set_enabled(false)), the scope reads no clock.
//
// Selection: CLIO_ENABLE && CLIO_ENABLE_PROFILING, then CLIO_MOD_PROFILE_<mod> for registered
// modules or CLIO_DEFAULT_PROFILE. Compiled out, CLIO_PROFILE_SCOPE expands to ((void)0): no
// object, no clock read, no string, no descriptor. Enabled scopes emit a dictionary entry
// (kind 9, signature of the Profile record) whose id is the scope identity.

#pragma once

#include "clio/core/config.hpp"
#include "clio/core/pp.hpp"

#if CLIO_ENABLE && CLIO_ENABLE_PROFILING
#include "clio/core/descriptor.hpp"
#include "clio/profile/scope.hpp"
#endif

#ifndef CLIO_MODULE_NAME
#define CLIO_MODULE_NAME default
#endif

#define CLIO_DETAIL_PROFILE_ON(MOD)                                                                \
    CLIO_PP_IF(CLIO_PP_IS_ONE(CLIO_MOD_REG_##MOD), CLIO_PP_IS_ONE(CLIO_MOD_PROFILE_##MOD),         \
               CLIO_PP_IS_ONE(CLIO_DEFAULT_PROFILE))

#if CLIO_ENABLE && CLIO_ENABLE_PROFILING
#define CLIO_DETAIL_PROFILE_SCOPE(MOD, NAME) CLIO_DETAIL_PROFILE_SCOPE_I(MOD, NAME, __COUNTER__)
#define CLIO_DETAIL_PROFILE_SCOPE_I(MOD, NAME, N)                                                  \
    CLIO_PP_CAT(CLIO_DETAIL_PROFILE_SCOPE_, CLIO_DETAIL_PROFILE_ON(MOD))(MOD, NAME, N)
#define CLIO_DETAIL_PROFILE_SCOPE_0(MOD, NAME, N) ((void)0)
#define CLIO_DETAIL_PROFILE_SCOPE_1(MOD, NAME, N)                                                  \
    using CLIO_PP_CAT(clio_prof_t_, N) =                                                           \
        ::clio::profile::detail::scope_desc<#MOD, NAME, CLIO_DETAIL_FILE, __LINE__>;               \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] static constexpr auto CLIO_PP_CAT(              \
        clio_prof_dict_, N) = CLIO_PP_CAT(clio_prof_t_, N)::make();                                \
    ::clio::profile::scoped CLIO_PP_CAT(clio_prof_scope_, N)                                       \
    {                                                                                              \
        CLIO_PP_CAT(clio_prof_t_, N)::meta, NAME                                                   \
    }
#else
#define CLIO_DETAIL_PROFILE_SCOPE(MOD, NAME) ((void)0)
#endif

#define CLIO_PROFILE_SCOPE_M(MOD, NAME) CLIO_DETAIL_PROFILE_SCOPE(MOD, NAME)
#define CLIO_PROFILE_SCOPE(NAME) CLIO_DETAIL_PROFILE_SCOPE(CLIO_MODULE_NAME, NAME)

#define CLIO_PROFILE_ENABLED(MOD)                                                                  \
    (CLIO_ENABLE && CLIO_ENABLE_PROFILING && CLIO_DETAIL_PROFILE_ON_X(MOD))
#define CLIO_DETAIL_PROFILE_ON_X(MOD) CLIO_DETAIL_PROFILE_ON(MOD)
