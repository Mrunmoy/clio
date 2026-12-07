// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Every trace call site in this file is compiled out: module `network` is registered with
// TRACE OFF (tests/CMakeLists.txt), and the second function uses the global switch.

#define CLIO_MODULE_NAME network
#include "clio/trace.hpp"

int clio_elim_network(int v)
{
    CLIO_TRACE_SCOPE("clio_elim_marker_scope");
    CLIO_TRACE_BEGIN("clio_elim_marker_begin");
    CLIO_TRACE_INSTANT("clio_elim_marker_instant", v, "clio_elim_marker_arg");
    CLIO_TRACE_COUNTER("clio_elim_marker_counter", v);
    CLIO_TRACE_ASYNC_BEGIN("clio_elim_marker_async", v);
    CLIO_TRACE_ASYNC_END("clio_elim_marker_async", v);
    CLIO_TRACE_END("clio_elim_marker_begin");
    return v + 1;
}
