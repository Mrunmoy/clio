// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Metric declarations with compile-time identities and dictionary entries.
//
//   #include <clio/metrics.hpp>
//
//   CLIO_METRIC_COUNTER(rx_packets, "rx_packets", "packets");
//   static constexpr std::int64_t k_lat_bounds[] = {100, 500, 1000, 5000};
//   CLIO_METRIC_HISTOGRAM(rx_latency, "rx_latency", "us", k_lat_bounds);
//
//   clio::metrics::counter rx;
//   registry.add(rx_packets, rx);
//   CLIO_METRIC_INC(rx);                  // or rx.inc()
//
// Each declaration defines a constexpr clio::metrics::metric_descriptor named VAR whose `id` is
// the dictionary identity (kind 5, text = name, unit in field names) and emits one dictionary
// entry. Declarations work at namespace and block scope; bounds must have static storage.
//
// Selection: CLIO_ENABLE && CLIO_ENABLE_METRICS, then CLIO_MOD_METRICS_<mod> for registered
// modules or CLIO_DEFAULT_METRICS (module = CLIO_MODULE_NAME or the _M argument). When compiled
// out, VAR is an empty descriptor (no strings, no dictionary entry); registry::add() returns
// status::disabled for it and leaves the handle inert, and the update macros expand to
// ((void)0) without evaluating their arguments.

#pragma once

#include "clio/core/config.hpp"
#include "clio/core/pp.hpp"
#include "clio/metrics/registry.hpp"

#if CLIO_ENABLE && CLIO_ENABLE_METRICS
#include "clio/core/descriptor.hpp"
#endif

#ifndef CLIO_MODULE_NAME
#define CLIO_MODULE_NAME default
#endif

#define CLIO_DETAIL_METRICS_ON(MOD)                                                                \
    CLIO_PP_IF(CLIO_PP_IS_ONE(CLIO_MOD_REG_##MOD), CLIO_PP_IS_ONE(CLIO_MOD_METRICS_##MOD),         \
               CLIO_PP_IS_ONE(CLIO_DEFAULT_METRICS))

#if CLIO_DISABLED_TYPECHECK
#define CLIO_DETAIL_METRICS_OFF(...) CLIO_PP_DISCARD_CHECKED(__VA_ARGS__)
#else
#define CLIO_DETAIL_METRICS_OFF(...) CLIO_PP_DISCARD(__VA_ARGS__)
#endif

#if CLIO_ENABLE && CLIO_ENABLE_METRICS

namespace clio::metrics::detail
{
template <class L, std::size_t N>
struct append_bucket_pairs;
template <class... T>
struct append_bucket_pairs<::clio::detail::type_list<T...>, 0>
{
    using type = ::clio::detail::type_list<T...>;
};
template <class... T, std::size_t N>
struct append_bucket_pairs<::clio::detail::type_list<T...>, N>
{
    using type =
        typename append_bucket_pairs<::clio::detail::type_list<T..., std::int64_t, std::uint64_t>,
                                     N - 1>::type;
};

// Argument types of a Metric record (docs/EVENT_FORMAT.md) for the dictionary signature.
template <metric_type T, std::size_t Buckets>
struct record_sig
{
    using type = ::clio::detail::type_list<std::uint32_t, std::int64_t, std::uint32_t>;
};
template <std::size_t Buckets>
struct record_sig<metric_type::min_max, Buckets>
{
    using type =
        ::clio::detail::type_list<std::uint32_t, std::int64_t, std::int64_t, std::uint64_t>;
};
template <std::size_t Buckets>
struct record_sig<metric_type::histogram, Buckets>
{
    using type = typename append_bucket_pairs<
        ::clio::detail::type_list<std::uint32_t, std::uint64_t, std::int64_t, std::uint32_t>,
        Buckets>::type;
};

template <class T, std::size_t N>
constexpr std::size_t count_of(const T (&)[N]) noexcept
{
    return N;
}
} // namespace clio::metrics::detail

#define CLIO_DETAIL_METRIC_DEF(MOD, VAR, TYPE, NAME, UNIT, BOUNDS, NBOUNDS)                        \
    CLIO_PP_CAT(CLIO_DETAIL_METRIC_DEF_, CLIO_DETAIL_METRICS_ON(MOD))                              \
    (MOD, VAR, TYPE, NAME, UNIT, BOUNDS, NBOUNDS)
#define CLIO_DETAIL_METRIC_DEF_0(MOD, VAR, TYPE, NAME, UNIT, BOUNDS, NBOUNDS)                      \
    [[maybe_unused]] constexpr ::clio::metrics::metric_descriptor VAR {}
#define CLIO_DETAIL_METRIC_DEF_1(MOD, VAR, TYPE, NAME, UNIT, BOUNDS, NBOUNDS)                      \
    using VAR##_clio_desc_t = ::clio::detail::descriptor<                                          \
        ::clio::wire::kind::metric, #MOD, ::clio::metrics::k_metric_level, NAME, CLIO_DETAIL_FILE, \
        __LINE__,                                                                                  \
        typename ::clio::metrics::detail::record_sig<::clio::metrics::metric_type::TYPE,           \
                                                     (NBOUNDS) + 1U>::type,                        \
        UNIT>;                                                                                     \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] static constexpr auto VAR##_clio_dict =         \
        VAR##_clio_desc_t::make();                                                                 \
    [[maybe_unused]] constexpr ::clio::metrics::metric_descriptor VAR                              \
    {                                                                                              \
        NAME, UNIT, #MOD, ::clio::metrics::metric_type::TYPE,                                      \
            ::clio::metrics::overflow_policy::saturate, VAR##_clio_desc_t::meta.event_id,          \
            VAR##_clio_desc_t::meta.module, BOUNDS, static_cast<std::uint8_t>(NBOUNDS)             \
    }

#define CLIO_DETAIL_METRIC_UPDATE(MOD, EXPR, ...)                                                  \
    CLIO_PP_CAT(CLIO_DETAIL_METRIC_UPDATE_, CLIO_DETAIL_METRICS_ON(MOD))(EXPR, __VA_ARGS__)
#define CLIO_DETAIL_METRIC_UPDATE_0(EXPR, ...) CLIO_DETAIL_METRICS_OFF(__VA_ARGS__)
#define CLIO_DETAIL_METRIC_UPDATE_1(EXPR, ...) (EXPR)

#else

#define CLIO_DETAIL_METRIC_DEF(MOD, VAR, TYPE, NAME, UNIT, BOUNDS, NBOUNDS)                        \
    [[maybe_unused]] constexpr ::clio::metrics::metric_descriptor VAR {}
#define CLIO_DETAIL_METRIC_UPDATE(MOD, EXPR, ...) CLIO_DETAIL_METRICS_OFF(__VA_ARGS__)

#endif

#define CLIO_METRIC_COUNTER_M(MOD, VAR, NAME, UNIT)                                                \
    CLIO_DETAIL_METRIC_DEF(MOD, VAR, counter, NAME, UNIT, nullptr, 0)
#define CLIO_METRIC_UP_DOWN_M(MOD, VAR, NAME, UNIT)                                                \
    CLIO_DETAIL_METRIC_DEF(MOD, VAR, up_down, NAME, UNIT, nullptr, 0)
#define CLIO_METRIC_GAUGE_M(MOD, VAR, NAME, UNIT)                                                  \
    CLIO_DETAIL_METRIC_DEF(MOD, VAR, gauge, NAME, UNIT, nullptr, 0)
#define CLIO_METRIC_HIGH_WATER_M(MOD, VAR, NAME, UNIT)                                             \
    CLIO_DETAIL_METRIC_DEF(MOD, VAR, high_water, NAME, UNIT, nullptr, 0)
#define CLIO_METRIC_MIN_MAX_M(MOD, VAR, NAME, UNIT)                                                \
    CLIO_DETAIL_METRIC_DEF(MOD, VAR, min_max, NAME, UNIT, nullptr, 0)
#define CLIO_METRIC_HISTOGRAM_M(MOD, VAR, NAME, UNIT, BOUNDS)                                      \
    CLIO_DETAIL_METRIC_DEF(MOD, VAR, histogram, NAME, UNIT, BOUNDS,                                \
                           ::clio::metrics::detail::count_of(BOUNDS))

#define CLIO_METRIC_COUNTER(VAR, NAME, UNIT)                                                       \
    CLIO_METRIC_COUNTER_M(CLIO_MODULE_NAME, VAR, NAME, UNIT)
#define CLIO_METRIC_UP_DOWN(VAR, NAME, UNIT)                                                       \
    CLIO_METRIC_UP_DOWN_M(CLIO_MODULE_NAME, VAR, NAME, UNIT)
#define CLIO_METRIC_GAUGE(VAR, NAME, UNIT) CLIO_METRIC_GAUGE_M(CLIO_MODULE_NAME, VAR, NAME, UNIT)
#define CLIO_METRIC_HIGH_WATER(VAR, NAME, UNIT)                                                    \
    CLIO_METRIC_HIGH_WATER_M(CLIO_MODULE_NAME, VAR, NAME, UNIT)
#define CLIO_METRIC_MIN_MAX(VAR, NAME, UNIT)                                                       \
    CLIO_METRIC_MIN_MAX_M(CLIO_MODULE_NAME, VAR, NAME, UNIT)
#define CLIO_METRIC_HISTOGRAM(VAR, NAME, UNIT, BOUNDS)                                             \
    CLIO_METRIC_HISTOGRAM_M(CLIO_MODULE_NAME, VAR, NAME, UNIT, BOUNDS)

// Updates through handles; compiled out with the module's metrics.
#define CLIO_METRIC_INC(H) CLIO_DETAIL_METRIC_UPDATE(CLIO_MODULE_NAME, (H).inc(), H)
#define CLIO_METRIC_ADD(H, N) CLIO_DETAIL_METRIC_UPDATE(CLIO_MODULE_NAME, (H).add(N), H, N)
#define CLIO_METRIC_SET(H, V) CLIO_DETAIL_METRIC_UPDATE(CLIO_MODULE_NAME, (H).set(V), H, V)
#define CLIO_METRIC_RECORD(H, V) CLIO_DETAIL_METRIC_UPDATE(CLIO_MODULE_NAME, (H).record(V), H, V)

#define CLIO_METRICS_ENABLED(MOD)                                                                  \
    (CLIO_ENABLE && CLIO_ENABLE_METRICS && CLIO_DETAIL_METRICS_ON_X(MOD))
#define CLIO_DETAIL_METRICS_ON_X(MOD) CLIO_DETAIL_METRICS_ON(MOD)
