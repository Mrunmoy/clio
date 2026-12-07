// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Tracing switched off globally for this translation unit (CLIO_ENABLE_TRACING=0) although the
// module `storage` has tracing compiled in elsewhere.

#include "clio/core/config.hpp"
#undef CLIO_ENABLE_TRACING
#define CLIO_ENABLE_TRACING 0
#define CLIO_MODULE_NAME storage
#include "clio/trace.hpp"

int clio_elim_global(int v)
{
    CLIO_TRACE_SCOPE("clio_elim_marker_gscope");
    CLIO_TRACE_INSTANT("clio_elim_marker_ginstant", v, "clio_elim_marker_garg");
    CLIO_TRACE_COUNTER("clio_elim_marker_gcounter", v);
    return v + 2;
}
