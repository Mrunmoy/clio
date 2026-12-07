// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/profile/host_clock.hpp"

#include <chrono>

namespace clio::profile::host
{

std::uint64_t steady_now_ns(void*) noexcept
{
    const auto d = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(d).count());
}

clock_source steady_clock_source(std::uint8_t domain_id) noexcept
{
    clock_source c;
    c.read = &steady_now_ns;
    c.domain.id = domain_id;
    c.domain.kind = clock_kind::monotonic;
    c.domain.sync = sync_state::unsynchronised;
    c.domain.counter_bits = 64;
    c.domain.frequency_hz = 1000000000U;
    c.domain.uncertainty_ns = 0xFFFFFFFFU;
    return c;
}

} // namespace clio::profile::host
