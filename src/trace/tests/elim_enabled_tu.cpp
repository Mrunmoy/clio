// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Positive control for the elimination scan: module `storage` has tracing compiled in.

#define CLIO_MODULE_NAME storage
#include "clio/trace.hpp"

int clio_elim_storage(int v)
{
    CLIO_TRACE_SCOPE("clio_elim_marker_scope");
    CLIO_TRACE_INSTANT("clio_elim_marker_instant", v);
    return v + 1;
}
