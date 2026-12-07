// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Identical application functionality in every elimination variant. ELIM_BASELINE builds the
// same code with no Clio instrumentation at all; every other variant differs only in the
// generated configuration header (check.py).

#include <cstdint>

#if !ELIM_BASELINE
#include "clio/log.hpp"
#include "clio/profile.hpp"
#include "clio/trace.hpp"
#endif

extern "C" int g_side_effects;
int g_side_effects = 0;

[[maybe_unused]] static unsigned observe(unsigned v)
{
    ++g_side_effects;
    return v;
}

extern "C" unsigned elim_work(unsigned n)
{
    unsigned acc = 0;
#if !ELIM_BASELINE
    CLIO_TRACE_SCOPE("elim_work_scope");
    CLIO_PROFILE_SCOPE("elim_work_profile");
    CLIO_LOG_M(storage, DEBUG, "ELIMSTR storage debug {}", observe(n));
    CLIO_LOG_M(storage, ERROR, "ELIMSTR storage error {}", observe(n));
    CLIO_LOG_M(network, WARNING, "ELIMSTR network warning {}", observe(n));
    CLIO_LOG_M(network, ERROR, "ELIMSTR network error {}", observe(n));
    CLIO_EVENT_M(storage, elimstr_event_write, n, acc);
#endif
    for (unsigned i = 0; i < n; ++i)
    {
        acc += i * 3U + 1U;
#if !ELIM_BASELINE
        CLIO_TRACE_INSTANT_M(storage, "elimstr_loop_step", i);
#endif
    }
    return acc;
}
