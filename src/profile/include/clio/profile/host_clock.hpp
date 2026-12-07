// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Hosted profiling clock over std::chrono::steady_clock (target clio::profile_host).
// Ticks are nanoseconds since an unspecified epoch; monotonic, not synchronised to UTC.

#pragma once

#include "clio/core/clock.hpp"

#include <cstdint>

namespace clio::profile::host
{

[[nodiscard]] std::uint64_t steady_now_ns(void* ctx = nullptr) noexcept;
[[nodiscard]] clock_source steady_clock_source(std::uint8_t domain_id = 0) noexcept;

} // namespace clio::profile::host
