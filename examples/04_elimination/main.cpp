// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 04: Complete logging, tracing, and profiling elimination (`CLIO_ENABLE=0` /
// `CLIO_PROFILE=release-silent`).
// Proves that when Clio is compiled out, no instrumentation arguments are evaluated and no Clio
// runtime library needs to be linked (zero Clio symbols in the binary).

#include "clio/log.hpp"
#include "clio/profile.hpp"
#include "clio/trace.hpp"

#include <cstdint>
#include <cstdio>

namespace
{

std::uint32_t g_evaluated = 0;

[[maybe_unused]] std::uint32_t expensive_computation(std::uint32_t x) noexcept
{
    ++g_evaluated;
    return x * 3U;
}

void run_instrumented_application() noexcept
{
    CLIO_PROFILE_SCOPE("run_instrumented_application");
    CLIO_TRACE_SCOPE("application_step");

    const std::uint32_t channel = 4U;
    CLIO_INFO("Starting channel {}", expensive_computation(channel));
    CLIO_WARNING("Transient spike {}", expensive_computation(99U));
    CLIO_ERROR("Critical path {}", expensive_computation(100U));
    CLIO_EVENT(sensor_sample, expensive_computation(1U), expensive_computation(2U));
    CLIO_TRACE_INSTANT("sample_ready", expensive_computation(7U));
    CLIO_TRACE_COUNTER("queue_depth", expensive_computation(8U));
}

} // namespace

int main()
{
    static_assert(!CLIO_ENABLE, "Example 04 must be compiled with CLIO_ENABLE=0");
    run_instrumented_application();

    std::printf("Elimination check: CLIO_ENABLE=%d evaluated=%u\n", CLIO_ENABLE, g_evaluated);
    return g_evaluated == 0U ? 0 : 1;
}
