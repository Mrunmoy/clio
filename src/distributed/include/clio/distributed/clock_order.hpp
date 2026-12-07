// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Cross-device time comparison with explicit uncertainty.
//
// Timestamps from different devices (or different clock domains) are ordered only when both are
// on a common time scale (clock_kind::realtime_unix), both clocks are synchronised (or in
// holdover with a known bound), and their uncertainty intervals [t - u, t + u] do not overlap.
// Everything else is order::concurrent_unknown: Clio never claims an order it cannot prove.
// Timestamps of the same clock (same clock_key and domain id) are compared directly.
//
// Pure functions; safe in any context.

#pragma once

#include "clio/core/clock.hpp"
#include "clio/core/types.hpp"

#include <cstdint>

namespace clio::distributed
{

inline constexpr std::uint32_t k_uncertainty_unknown = 0xFFFFFFFFU;

struct time_estimate
{
    std::uint64_t clock_key = 0; // identifies the clock instance, e.g. device or session id
    std::uint8_t domain_id = 0;
    clock_kind kind = clock_kind::raw_counter;
    sync_state sync = sync_state::unknown;
    std::int64_t ns = 0;                                  // nanoseconds on the domain's time scale
    std::uint32_t uncertainty_ns = k_uncertainty_unknown; // +/- bound around ns
};

// Uncertainty usable for cross-clock comparison: the domain's bound if it is synchronised or in
// holdover, otherwise unknown.
[[nodiscard]] std::uint32_t effective_uncertainty(const clock_domain& d) noexcept;

// Converts raw ticks of a domain to an estimate. realtime_unix ticks are already nanoseconds
// (docs/EVENT_FORMAT.md); other kinds are scaled by frequency_hz. unsupported if the frequency
// is unknown for a non-realtime domain; no_space if the result does not fit int64.
status to_estimate(const clock_domain& d, std::uint64_t clock_key, std::uint64_t ticks,
                   time_estimate& out) noexcept;

enum class order : std::uint8_t
{
    before,
    after,
    concurrent_unknown,
};

// Order of a relative to b.
[[nodiscard]] order compare(const time_estimate& a, const time_estimate& b) noexcept;

} // namespace clio::distributed
