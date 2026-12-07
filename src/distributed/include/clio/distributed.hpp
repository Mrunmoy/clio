// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Distributed span records with a compile-time trace point.
//
//   #include <clio/distributed.hpp>          // link clio::distributed_export
//   CLIO_DISTRIBUTED_SPAN("rpc_handle", ctx); // one op-40 Trace record via log::installed()
//
// Selection: CLIO_ENABLE && CLIO_ENABLE_DISTRIBUTED_TRACING, then the module's tracing flag
// (CLIO_MOD_TRACE_<mod> / CLIO_DEFAULT_TRACE). Compiled out, the macro expands to ((void)0) and
// does not evaluate its context argument. Id generation, W3C propagation and clock comparison
// (clio::distributed, no logging dependency) are plain functions and stay available.

#pragma once

#include "clio/core/config.hpp"
#include "clio/core/pp.hpp"

#if CLIO_ENABLE && CLIO_ENABLE_DISTRIBUTED_TRACING
#include "clio/distributed/export.hpp"
#endif

#ifndef CLIO_MODULE_NAME
#define CLIO_MODULE_NAME default
#endif

#define CLIO_DETAIL_DTRACE_ON(MOD)                                                                 \
    CLIO_PP_IF(CLIO_PP_IS_ONE(CLIO_MOD_REG_##MOD), CLIO_PP_IS_ONE(CLIO_MOD_TRACE_##MOD),           \
               CLIO_PP_IS_ONE(CLIO_DEFAULT_TRACE))

#if CLIO_DISABLED_TYPECHECK
#define CLIO_DETAIL_DTRACE_OFF(...) CLIO_PP_DISCARD_CHECKED(__VA_ARGS__)
#else
#define CLIO_DETAIL_DTRACE_OFF(...) CLIO_PP_DISCARD(__VA_ARGS__)
#endif

#if CLIO_ENABLE && CLIO_ENABLE_DISTRIBUTED_TRACING
#define CLIO_DETAIL_DISTRIBUTED_SPAN(MOD, NAME, CTX)                                               \
    CLIO_PP_CAT(CLIO_DETAIL_DISTRIBUTED_SPAN_, CLIO_DETAIL_DTRACE_ON(MOD))(MOD, NAME, CTX)
#define CLIO_DETAIL_DISTRIBUTED_SPAN_0(MOD, NAME, CTX) CLIO_DETAIL_DTRACE_OFF(CTX)
#define CLIO_DETAIL_DISTRIBUTED_SPAN_1(MOD, NAME, CTX)                                             \
    do                                                                                             \
    {                                                                                              \
        ::clio::log::logger* clio_dl_ = ::clio::log::installed();                                  \
        if (clio_dl_ != nullptr)                                                                   \
        {                                                                                          \
            using clio_dd_t_ =                                                                     \
                ::clio::distributed::span_desc<#MOD, NAME, CLIO_DETAIL_FILE, __LINE__>;            \
            [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] static constexpr auto clio_dd_ =        \
                clio_dd_t_::make();                                                                \
            (void)::clio::distributed::emit_span(*clio_dl_, clio_dd_t_::meta, (CTX));              \
        }                                                                                          \
    } while (false)
#else
#define CLIO_DETAIL_DISTRIBUTED_SPAN(MOD, NAME, CTX) CLIO_DETAIL_DTRACE_OFF(CTX)
#endif

#define CLIO_DISTRIBUTED_SPAN_M(MOD, NAME, CTX) CLIO_DETAIL_DISTRIBUTED_SPAN(MOD, NAME, CTX)
#define CLIO_DISTRIBUTED_SPAN(NAME, CTX) CLIO_DETAIL_DISTRIBUTED_SPAN(CLIO_MODULE_NAME, NAME, CTX)
