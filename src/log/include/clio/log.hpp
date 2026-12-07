// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Logging and structured event instrumentation.
//
//   #define CLIO_MODULE_NAME storage   // optional; or set by clio_register_module(TARGET ...)
//   #include <clio/log.hpp>
//
//   CLIO_DEBUG("Writing {} bytes", size);
//   CLIO_EVENT(storage_write_started, size, block);
//   CLIO_LOG_M(network, WARNING, "Link down");      // explicit module, usable in headers
//
// Selection happens in the preprocessor (docs/CONFIGURATION.md). A call site whose module and
// level are not compiled in expands to ((void)0): arguments are not evaluated, no timestamp is
// read, and no string or descriptor is emitted. Enabled call sites check the runtime filter
// before evaluating any argument.

#pragma once

#include "clio/core/config.hpp"
#include "clio/core/pp.hpp"

#if CLIO_ENABLE && CLIO_ENABLE_LOGGING
#include "clio/core/descriptor.hpp"
#include "clio/log/logger.hpp"
#endif

#ifndef CLIO_MODULE_NAME
#define CLIO_MODULE_NAME default
#endif

// 1 if module MOD has log level L (0..8) compiled in.
#define CLIO_DETAIL_LOG_ON(MOD, L)                                                                 \
    CLIO_PP_IF(CLIO_PP_IS_ONE(CLIO_MOD_REG_##MOD), CLIO_PP_IS_ONE(CLIO_MOD_LOG_##MOD##_##L),       \
               CLIO_PP_IS_ONE(CLIO_DEFAULT_LOG_##L))

// Dense runtime-filter index of a module (0 when unregistered).
#define CLIO_DETAIL_MOD_INDEX(MOD)                                                                 \
    CLIO_PP_IF(CLIO_PP_IS_ONE(CLIO_MOD_REG_##MOD), CLIO_MOD_IDX_##MOD, 0)

#if CLIO_DISABLED_TYPECHECK
#define CLIO_DETAIL_OFF(...) CLIO_PP_DISCARD_CHECKED(__VA_ARGS__)
#else
#define CLIO_DETAIL_OFF(...) CLIO_PP_DISCARD(__VA_ARGS__)
#endif

#if CLIO_ENABLE && CLIO_ENABLE_LOGGING

#define CLIO_DETAIL_LOG(MOD, L, ...) CLIO_DETAIL_LOG_I(MOD, L, __VA_ARGS__)
#define CLIO_DETAIL_LOG_I(MOD, L, ...)                                                             \
    CLIO_PP_CAT(CLIO_DETAIL_LOG_SEL_, CLIO_DETAIL_LOG_ON(MOD, L))(MOD, L, __VA_ARGS__)
#define CLIO_DETAIL_LOG_SEL_0(MOD, L, ...) CLIO_DETAIL_OFF(__VA_ARGS__)
#define CLIO_DETAIL_LOG_SEL_1(MOD, L, FMT, ...)                                                    \
    do                                                                                             \
    {                                                                                              \
        if (::clio::log::detail::admit(CLIO_DETAIL_MOD_INDEX(MOD), L))                             \
        {                                                                                          \
            using clio_desc_t_ =                                                                   \
                ::clio::detail::descriptor<::clio::wire::kind::log, #MOD, L, FMT,                  \
                                           CLIO_DETAIL_FILE, __LINE__,                             \
                                           decltype(::clio::detail::signature(__VA_ARGS__)), "">;  \
            CLIO_DETAIL_DICT_ENTRY(clio_desc_t_);                                                  \
            ::clio::log::detail::emit(clio_desc_t_::meta __VA_OPT__(, ) __VA_ARGS__);              \
        }                                                                                          \
    } while (false)

#else
#define CLIO_DETAIL_LOG(MOD, L, ...) CLIO_DETAIL_OFF(__VA_ARGS__)
#endif

#if CLIO_ENABLE && CLIO_ENABLE_LOGGING && CLIO_ENABLE_BINARY_LOGGING
#define CLIO_DETAIL_EVENT(MOD, NAME, ...) CLIO_DETAIL_EVENT_I(MOD, NAME, __VA_ARGS__)
#define CLIO_DETAIL_EVENT_I(MOD, NAME, ...)                                                        \
    CLIO_PP_CAT(CLIO_DETAIL_EVENT_SEL_, CLIO_DETAIL_LOG_ON(MOD, 2))(MOD, NAME, __VA_ARGS__)
#define CLIO_DETAIL_EVENT_SEL_0(MOD, NAME, ...) CLIO_DETAIL_OFF(__VA_ARGS__)
#define CLIO_DETAIL_EVENT_SEL_1(MOD, NAME, ...)                                                    \
    do                                                                                             \
    {                                                                                              \
        if (::clio::log::detail::admit(CLIO_DETAIL_MOD_INDEX(MOD), 2))                             \
        {                                                                                          \
            using clio_desc_t_ = ::clio::detail::descriptor<                                       \
                ::clio::wire::kind::event, #MOD, 2, #NAME, CLIO_DETAIL_FILE, __LINE__,             \
                decltype(::clio::detail::signature(__VA_ARGS__)), "" #__VA_ARGS__>;                \
            CLIO_DETAIL_DICT_ENTRY(clio_desc_t_);                                                  \
            ::clio::log::detail::emit(clio_desc_t_::meta __VA_OPT__(, ) __VA_ARGS__);              \
        }                                                                                          \
    } while (false)
#else
#define CLIO_DETAIL_EVENT(MOD, NAME, ...) CLIO_DETAIL_OFF(__VA_ARGS__)
#endif

#define CLIO_LEVEL_NUM_TRACE 0
#define CLIO_LEVEL_NUM_DEBUG 1
#define CLIO_LEVEL_NUM_INFO 2
#define CLIO_LEVEL_NUM_NOTICE 3
#define CLIO_LEVEL_NUM_WARNING 4
#define CLIO_LEVEL_NUM_ERROR 5
#define CLIO_LEVEL_NUM_CRITICAL 6
#define CLIO_LEVEL_NUM_ALERT 7
#define CLIO_LEVEL_NUM_EMERGENCY 8

// Explicit module and level: CLIO_LOG_M(storage, DEBUG, "fmt", args...)
#define CLIO_LOG_M(MOD, LEVEL, ...) CLIO_DETAIL_LOG(MOD, CLIO_LEVEL_NUM_##LEVEL, __VA_ARGS__)
#define CLIO_EVENT_M(MOD, NAME, ...) CLIO_DETAIL_EVENT(MOD, NAME, __VA_ARGS__)

#define CLIO_TRACE(...) CLIO_DETAIL_LOG(CLIO_MODULE_NAME, 0, __VA_ARGS__)
#define CLIO_DEBUG(...) CLIO_DETAIL_LOG(CLIO_MODULE_NAME, 1, __VA_ARGS__)
#define CLIO_INFO(...) CLIO_DETAIL_LOG(CLIO_MODULE_NAME, 2, __VA_ARGS__)
#define CLIO_NOTICE(...) CLIO_DETAIL_LOG(CLIO_MODULE_NAME, 3, __VA_ARGS__)
#define CLIO_WARNING(...) CLIO_DETAIL_LOG(CLIO_MODULE_NAME, 4, __VA_ARGS__)
#define CLIO_ERROR(...) CLIO_DETAIL_LOG(CLIO_MODULE_NAME, 5, __VA_ARGS__)
#define CLIO_CRITICAL(...) CLIO_DETAIL_LOG(CLIO_MODULE_NAME, 6, __VA_ARGS__)
#define CLIO_ALERT(...) CLIO_DETAIL_LOG(CLIO_MODULE_NAME, 7, __VA_ARGS__)
#define CLIO_EMERGENCY(...) CLIO_DETAIL_LOG(CLIO_MODULE_NAME, 8, __VA_ARGS__)
#define CLIO_EVENT(NAME, ...) CLIO_DETAIL_EVENT(CLIO_MODULE_NAME, NAME, __VA_ARGS__)

// Compile-time query, usable in #if-free C++ code: true when (module, level) is compiled in.
#define CLIO_LOG_ENABLED(MOD, LEVEL)                                                               \
    (CLIO_ENABLE && CLIO_ENABLE_LOGGING && CLIO_DETAIL_LOG_ON_X(MOD, CLIO_LEVEL_NUM_##LEVEL))
#define CLIO_DETAIL_LOG_ON_X(MOD, L) CLIO_DETAIL_LOG_ON(MOD, L)
