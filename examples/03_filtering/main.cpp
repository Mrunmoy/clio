// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 03: Compile-time and runtime filtering (global severity, per-module severity, and
// 1-in-N runtime sampling).

#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"

#include <cstdint>
#include <cstdio>

namespace
{

alignas(8) std::uint8_t g_ring_mem[4096];
std::uint32_t g_arg_evals = 0;

std::uint32_t tracked_arg(std::uint32_t v) noexcept
{
    ++g_arg_evals;
    return v;
}

} // namespace

int main()
{
    clio::buffer::mpsc_ring ring;
    if (!clio::ok(ring.init(g_ring_mem, sizeof g_ring_mem)))
    {
        return 1;
    }

    clio::log::logger logger;
    if (!clio::ok(logger.init(ring)))
    {
        return 1;
    }
    clio::log::filter filter;
    clio::log::install(&logger);
    clio::log::install_filter(&filter);

    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring)))
    {
        return 1;
    }
    clio::sinks::null_sink sink;
    if (!clio::ok(dispatch.attach(sink)))
    {
        return 1;
    }

    // 1. Compile-time filtering: with default CLIO_DEFAULT_LOG_LEVEL=INFO, TRACE and DEBUG are
    // compiled out and never evaluate their arguments.
    g_arg_evals = 0;
    CLIO_TRACE("trace detail {}", tracked_arg(1U));
    CLIO_DEBUG("debug detail {}", tracked_arg(2U));
    const std::uint32_t evals_after_compiled_out = g_arg_evals;
    const bool trace_compiled = CLIO_LOG_ENABLED(default, TRACE);
    const bool info_compiled = CLIO_LOG_ENABLED(default, INFO);

    // 2. Runtime global threshold: raise threshold to WARNING.
    filter.set_global(clio::level::warning);
    CLIO_INFO("filtered at runtime {}", tracked_arg(10U));
    CLIO_WARNING("admitted at runtime {}", tracked_arg(11U));
    const std::uint32_t evals_after_global = g_arg_evals;

    // 3. Per-module runtime override on unregistered module index 0: raise to ERROR, then clear.
    if (!clio::ok(filter.set_module(0U, clio::level::error)))
    {
        return 1;
    }
    CLIO_WARNING("blocked by module override {}", tracked_arg(20U));
    CLIO_ERROR("passed module override {}", tracked_arg(21U));
    if (!clio::ok(filter.clear_module(0U)))
    {
        return 1;
    }
    const std::uint32_t evals_after_module = g_arg_evals;

    // 4. Runtime 1-in-N sampling: admit 1 out of every 4 INFO records.
    filter.set_global(clio::level::info);
    filter.set_global_sample(4U);
    const std::uint32_t before_sample = logger.stats().emitted;
    for (std::uint32_t i = 0; i < 12U; ++i)
    {
        CLIO_INFO("sampled tick {}", tracked_arg(i));
    }
    const std::uint32_t sampled_emitted = logger.stats().emitted - before_sample;
    filter.set_global_sample(1U);

    while (dispatch.drain(32U) != 0U)
    {
    }
    if (!clio::ok(dispatch.flush()))
    {
        return 1;
    }

    std::printf("Summary: trace_compiled=%d info_compiled=%d evals(compiled_out=%u global=%u "
                "module=%u total=%u) sampled=%u/12\n",
                trace_compiled ? 1 : 0, info_compiled ? 1 : 0, evals_after_compiled_out,
                evals_after_global, evals_after_module, g_arg_evals, sampled_emitted);

    clio::log::install_filter(nullptr);
    clio::log::install(nullptr);

    const bool ok_compiled = !trace_compiled ? (evals_after_compiled_out == 0U) : true;
    const bool ok_runtime = (evals_after_global == evals_after_compiled_out + 1U) &&
                            (evals_after_module == evals_after_global + 1U) &&
                            (sampled_emitted == 3U);
    return (ok_compiled && ok_runtime) ? 0 : 1;
}
