// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Preprocessor helpers used by the instrumentation front ends.
//
// CLIO_PP_IS_ONE(x) expands to 1 when x is a macro defined as 1 and to 0 otherwise (including
// when x is not a macro at all). This lets generated configuration headers enable a module and
// level by defining a single macro, and lets the call-site macros select the enabled or disabled
// expansion entirely in the preprocessor.

#pragma once

#define CLIO_PP_CAT(a, b) CLIO_PP_CAT_I(a, b)
#define CLIO_PP_CAT_I(a, b) a##b
#define CLIO_PP_CAT3(a, b, c) CLIO_PP_CAT(CLIO_PP_CAT(a, b), c)
#define CLIO_PP_CAT4(a, b, c, d) CLIO_PP_CAT(CLIO_PP_CAT3(a, b, c), d)
#define CLIO_PP_STR(x) CLIO_PP_STR_I(x)
#define CLIO_PP_STR_I(x) #x

#define CLIO_PP_PLACEHOLDER_1 0,
#define CLIO_PP_IS_ONE(x) CLIO_PP_IS_ONE_I(x)
#define CLIO_PP_IS_ONE_I(x) CLIO_PP_IS_ONE_II(CLIO_PP_PLACEHOLDER_##x)
#define CLIO_PP_IS_ONE_II(arg_or_junk) CLIO_PP_IS_ONE_III(arg_or_junk 1, 0)
#define CLIO_PP_IS_ONE_III(ignored, val, ...) val

#define CLIO_PP_IF(c, t, f) CLIO_PP_CAT(CLIO_PP_IF_, c)(t, f)
#define CLIO_PP_IF_1(t, f) t
#define CLIO_PP_IF_0(t, f) f

#define CLIO_PP_AND(a, b) CLIO_PP_CAT3(CLIO_PP_AND_, a, b)
#define CLIO_PP_AND_00 0
#define CLIO_PP_AND_01 0
#define CLIO_PP_AND_10 0
#define CLIO_PP_AND_11 1

#define CLIO_PP_BOOL(x) CLIO_PP_CAT(CLIO_PP_BOOL_, x)
#define CLIO_PP_BOOL_0 0
#define CLIO_PP_BOOL_1 1

// Unevaluated use of call-site arguments for CLIO_DISABLED_TYPECHECK builds.
#define CLIO_PP_DISCARD_CHECKED(...) ((void)sizeof(::clio::detail::discard_args(__VA_ARGS__)))
#define CLIO_PP_DISCARD(...) ((void)0)

#ifdef __cplusplus
namespace clio::detail
{
// Parameters are taken by value on purpose: binding a reference, even in an unevaluated
// operand, marks the caller's locals address-taken in GCC at -O0, which changes the generated
// code (stack slots, -fstack-protector-strong canaries). tests/elimination verifies identity.
template <class... A>
constexpr int discard_args(A...) noexcept
{
    return 0;
}
} // namespace clio::detail
#endif
