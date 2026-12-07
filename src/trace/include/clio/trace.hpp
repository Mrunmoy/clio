// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Tracing instrumentation.
//
//   #include <clio/trace.hpp>
//
//   void parse()
//   {
//       CLIO_TRACE_SCOPE("parse");                 // span for the enclosing block
//       CLIO_TRACE_INSTANT("header_ok", len, crc); // instant with arguments
//       CLIO_TRACE_COUNTER("queue_depth", depth);
//   }
//   CLIO_TRACE_BEGIN("flush"); ... CLIO_TRACE_END("flush");   // same context, LIFO
//   CLIO_TRACE_ASYNC_BEGIN("dma", id); ... CLIO_TRACE_ASYNC_END("dma", id); // any context
//
// Names are string literals. CLIO_TRACE(...) is the TRACE-level log macro from <clio/log.hpp>;
// tracing macros all start with CLIO_TRACE_.
//
// Selection: CLIO_ENABLE && CLIO_ENABLE_TRACING, then per module CLIO_MOD_TRACE_<mod> for
// registered modules or CLIO_DEFAULT_TRACE for unregistered ones (module = CLIO_MODULE_NAME, or
// the first argument of the _M variants). A call site that is not compiled in expands to
// ((void)0): no object, no timestamp read, no argument evaluation, no string, no descriptor.
// Enabled call sites check the runtime switch (clio::trace::set_enabled) before evaluating any
// argument or reading a timestamp.

#pragma once

#include "clio/core/config.hpp"
#include "clio/core/pp.hpp"

#if CLIO_ENABLE && CLIO_ENABLE_TRACING
#include "clio/core/descriptor.hpp"
#include "clio/trace/tracer.hpp"
#endif

#ifndef CLIO_MODULE_NAME
#define CLIO_MODULE_NAME default
#endif

// 1 if tracing is compiled in for module MOD.
#define CLIO_DETAIL_TRACE_ON(MOD)                                                                  \
    CLIO_PP_IF(CLIO_PP_IS_ONE(CLIO_MOD_REG_##MOD), CLIO_PP_IS_ONE(CLIO_MOD_TRACE_##MOD),           \
               CLIO_PP_IS_ONE(CLIO_DEFAULT_TRACE))

#if CLIO_DISABLED_TYPECHECK
#define CLIO_DETAIL_TRACE_OFF(...) CLIO_PP_DISCARD_CHECKED(__VA_ARGS__)
#else
#define CLIO_DETAIL_TRACE_OFF(...) CLIO_PP_DISCARD(__VA_ARGS__)
#endif

#if CLIO_ENABLE && CLIO_ENABLE_TRACING

#define CLIO_DETAIL_TRACE_DICT(D, N)                                                               \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] static constexpr auto CLIO_PP_CAT(              \
        clio_trace_dict_, N) = D::make()

#define CLIO_DETAIL_TRACE_SEL(MOD) CLIO_PP_CAT(CLIO_DETAIL_TRACE_SEL_, CLIO_DETAIL_TRACE_ON(MOD))

// Scope: declares the span object in the enclosing block.
#define CLIO_DETAIL_TRACE_SCOPE(MOD, NAME) CLIO_DETAIL_TRACE_SCOPE_I(MOD, NAME, __COUNTER__)
#define CLIO_DETAIL_TRACE_SCOPE_I(MOD, NAME, N)                                                    \
    CLIO_PP_CAT(CLIO_DETAIL_TRACE_SCOPE_, CLIO_DETAIL_TRACE_ON(MOD))(MOD, NAME, N)
#define CLIO_DETAIL_TRACE_SCOPE_0(MOD, NAME, N) ((void)0)
#define CLIO_DETAIL_TRACE_SCOPE_1(MOD, NAME, N)                                                    \
    using CLIO_PP_CAT(clio_tsb_t_, N) =                                                            \
        ::clio::trace::detail::begin_desc<#MOD, NAME, CLIO_DETAIL_FILE, __LINE__>;                 \
    using CLIO_PP_CAT(clio_tse_t_, N) =                                                            \
        ::clio::trace::detail::end_desc<#MOD, NAME, CLIO_DETAIL_FILE, __LINE__>;                   \
    CLIO_DETAIL_TRACE_DICT(CLIO_PP_CAT(clio_tsb_t_, N), CLIO_PP_CAT(b, N));                        \
    CLIO_DETAIL_TRACE_DICT(CLIO_PP_CAT(clio_tse_t_, N), CLIO_PP_CAT(e, N));                        \
    ::clio::trace::scope CLIO_PP_CAT(clio_trace_scope_, N)                                         \
    {                                                                                              \
        CLIO_PP_CAT(clio_tsb_t_, N)::meta, CLIO_PP_CAT(clio_tse_t_, N)::meta,                      \
            ::clio::trace::detail::name_key_v<#MOD, NAME>                                          \
    }

#define CLIO_DETAIL_TRACE_BEGIN(MOD, NAME)                                                         \
    CLIO_PP_CAT(CLIO_DETAIL_TRACE_BEGIN_, CLIO_DETAIL_TRACE_ON(MOD))(MOD, NAME)
#define CLIO_DETAIL_TRACE_BEGIN_0(MOD, NAME) ((void)0)
#define CLIO_DETAIL_TRACE_BEGIN_1(MOD, NAME)                                                       \
    do                                                                                             \
    {                                                                                              \
        if (::clio::trace::detail::active())                                                       \
        {                                                                                          \
            using clio_td_t_ =                                                                     \
                ::clio::trace::detail::begin_desc<#MOD, NAME, CLIO_DETAIL_FILE, __LINE__>;         \
            CLIO_DETAIL_TRACE_DICT(clio_td_t_, b);                                                 \
            (void)::clio::trace::detail::begin_span(                                               \
                clio_td_t_::meta, ::clio::trace::detail::name_key_v<#MOD, NAME>);                  \
        }                                                                                          \
    } while (false)

#define CLIO_DETAIL_TRACE_END(MOD, NAME)                                                           \
    CLIO_PP_CAT(CLIO_DETAIL_TRACE_END_, CLIO_DETAIL_TRACE_ON(MOD))(MOD, NAME)
#define CLIO_DETAIL_TRACE_END_0(MOD, NAME) ((void)0)
#define CLIO_DETAIL_TRACE_END_1(MOD, NAME)                                                         \
    do                                                                                             \
    {                                                                                              \
        if (::clio::trace::detail::active())                                                       \
        {                                                                                          \
            using clio_td_t_ =                                                                     \
                ::clio::trace::detail::end_desc<#MOD, NAME, CLIO_DETAIL_FILE, __LINE__>;           \
            CLIO_DETAIL_TRACE_DICT(clio_td_t_, e);                                                 \
            ::clio::trace::detail::end_named(clio_td_t_::meta,                                     \
                                             ::clio::trace::detail::name_key_v<#MOD, NAME>);       \
        }                                                                                          \
    } while (false)

#define CLIO_DETAIL_TRACE_INSTANT(MOD, NAME, ...)                                                  \
    CLIO_PP_CAT(CLIO_DETAIL_TRACE_INSTANT_, CLIO_DETAIL_TRACE_ON(MOD))(MOD, NAME, __VA_ARGS__)
#define CLIO_DETAIL_TRACE_INSTANT_0(MOD, NAME, ...) CLIO_DETAIL_TRACE_OFF(__VA_ARGS__)
#define CLIO_DETAIL_TRACE_INSTANT_1(MOD, NAME, ...)                                                \
    do                                                                                             \
    {                                                                                              \
        if (::clio::trace::detail::active())                                                       \
        {                                                                                          \
            using clio_td_t_ = ::clio::detail::descriptor<                                         \
                ::clio::wire::kind::trace, #MOD, ::clio::trace::k_trace_level, NAME,               \
                CLIO_DETAIL_FILE, __LINE__,                                                        \
                decltype(::clio::detail::signature(std::uint32_t {} __VA_OPT__(, ) __VA_ARGS__)),  \
                "op" __VA_OPT__(",") #__VA_ARGS__>;                                                \
            CLIO_DETAIL_TRACE_DICT(clio_td_t_, i);                                                 \
            ::clio::trace::detail::emit_op(clio_td_t_::meta,                                       \
                                           ::clio::trace::op::instant __VA_OPT__(, ) __VA_ARGS__); \
        }                                                                                          \
    } while (false)

#define CLIO_DETAIL_TRACE_COUNTER(MOD, NAME, VALUE)                                                \
    CLIO_PP_CAT(CLIO_DETAIL_TRACE_COUNTER_, CLIO_DETAIL_TRACE_ON(MOD))(MOD, NAME, VALUE)
#define CLIO_DETAIL_TRACE_COUNTER_0(MOD, NAME, VALUE) CLIO_DETAIL_TRACE_OFF(VALUE)
#define CLIO_DETAIL_TRACE_COUNTER_1(MOD, NAME, VALUE)                                              \
    do                                                                                             \
    {                                                                                              \
        if (::clio::trace::detail::active())                                                       \
        {                                                                                          \
            using clio_td_t_ =                                                                     \
                ::clio::trace::detail::counter_desc<#MOD, NAME, CLIO_DETAIL_FILE, __LINE__>;       \
            CLIO_DETAIL_TRACE_DICT(clio_td_t_, c);                                                 \
            ::clio::trace::detail::emit_op(clio_td_t_::meta, ::clio::trace::op::counter,           \
                                           static_cast<std::int64_t>(VALUE));                      \
        }                                                                                          \
    } while (false)

#define CLIO_DETAIL_TRACE_ASYNC(MOD, NAME, ID, OP)                                                 \
    CLIO_PP_CAT(CLIO_DETAIL_TRACE_ASYNC_, CLIO_DETAIL_TRACE_ON(MOD))(MOD, NAME, ID, OP)
#define CLIO_DETAIL_TRACE_ASYNC_0(MOD, NAME, ID, OP) CLIO_DETAIL_TRACE_OFF(ID)
#define CLIO_DETAIL_TRACE_ASYNC_1(MOD, NAME, ID, OP)                                               \
    do                                                                                             \
    {                                                                                              \
        if (::clio::trace::detail::active())                                                       \
        {                                                                                          \
            using clio_td_t_ =                                                                     \
                ::clio::trace::detail::async_desc<#MOD, NAME, CLIO_DETAIL_FILE, __LINE__>;         \
            CLIO_DETAIL_TRACE_DICT(clio_td_t_, a);                                                 \
            ::clio::trace::detail::emit_op(clio_td_t_::meta, ::clio::trace::op::OP,                \
                                           static_cast<std::uint64_t>(ID));                        \
        }                                                                                          \
    } while (false)

#else
#define CLIO_DETAIL_TRACE_SCOPE(MOD, NAME) ((void)0)
#define CLIO_DETAIL_TRACE_BEGIN(MOD, NAME) ((void)0)
#define CLIO_DETAIL_TRACE_END(MOD, NAME) ((void)0)
#define CLIO_DETAIL_TRACE_INSTANT(MOD, NAME, ...) CLIO_DETAIL_TRACE_OFF(__VA_ARGS__)
#define CLIO_DETAIL_TRACE_COUNTER(MOD, NAME, VALUE) CLIO_DETAIL_TRACE_OFF(VALUE)
#define CLIO_DETAIL_TRACE_ASYNC(MOD, NAME, ID, OP) CLIO_DETAIL_TRACE_OFF(ID)
#endif

#define CLIO_TRACE_SCOPE_M(MOD, NAME) CLIO_DETAIL_TRACE_SCOPE(MOD, NAME)
#define CLIO_TRACE_BEGIN_M(MOD, NAME) CLIO_DETAIL_TRACE_BEGIN(MOD, NAME)
#define CLIO_TRACE_END_M(MOD, NAME) CLIO_DETAIL_TRACE_END(MOD, NAME)
#define CLIO_TRACE_INSTANT_M(MOD, NAME, ...) CLIO_DETAIL_TRACE_INSTANT(MOD, NAME, __VA_ARGS__)
#define CLIO_TRACE_COUNTER_M(MOD, NAME, VALUE) CLIO_DETAIL_TRACE_COUNTER(MOD, NAME, VALUE)
#define CLIO_TRACE_ASYNC_BEGIN_M(MOD, NAME, ID) CLIO_DETAIL_TRACE_ASYNC(MOD, NAME, ID, async_begin)
#define CLIO_TRACE_ASYNC_END_M(MOD, NAME, ID) CLIO_DETAIL_TRACE_ASYNC(MOD, NAME, ID, async_end)

#define CLIO_TRACE_SCOPE(NAME) CLIO_DETAIL_TRACE_SCOPE(CLIO_MODULE_NAME, NAME)
#define CLIO_TRACE_BEGIN(NAME) CLIO_DETAIL_TRACE_BEGIN(CLIO_MODULE_NAME, NAME)
#define CLIO_TRACE_END(NAME) CLIO_DETAIL_TRACE_END(CLIO_MODULE_NAME, NAME)
#define CLIO_TRACE_INSTANT(NAME, ...) CLIO_DETAIL_TRACE_INSTANT(CLIO_MODULE_NAME, NAME, __VA_ARGS__)
#define CLIO_TRACE_COUNTER(NAME, VALUE) CLIO_DETAIL_TRACE_COUNTER(CLIO_MODULE_NAME, NAME, VALUE)
#define CLIO_TRACE_ASYNC_BEGIN(NAME, ID) CLIO_TRACE_ASYNC_BEGIN_M(CLIO_MODULE_NAME, NAME, ID)
#define CLIO_TRACE_ASYNC_END(NAME, ID) CLIO_TRACE_ASYNC_END_M(CLIO_MODULE_NAME, NAME, ID)

// Compile-time query: true when tracing is compiled in for module MOD.
#define CLIO_TRACE_ENABLED(MOD) (CLIO_ENABLE && CLIO_ENABLE_TRACING && CLIO_DETAIL_TRACE_ON_X(MOD))
#define CLIO_DETAIL_TRACE_ON_X(MOD) CLIO_DETAIL_TRACE_ON(MOD)
