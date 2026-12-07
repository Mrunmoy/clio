# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Ids, W3C Trace Context propagation, clock ordering: no logging, no transport dependency.
clio_add_module(clio_distributed ALIAS clio::distributed
    SOURCES trace_context.cpp w3c.cpp clock_order.cpp
    PUBLIC_DEPS clio::core)

# Optional distributed span Trace records (op 40) through clio::log.
if(TARGET clio::log)
    clio_add_module(clio_distributed_export ALIAS clio::distributed_export
        SOURCES export.cpp
        PUBLIC_DEPS clio::distributed clio::log)
endif()

if(CLIO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    clio_add_test(clio_distributed_tests
        SOURCES tests/test_ids.cpp tests/test_w3c_conformance.cpp tests/test_tracestate.cpp
                tests/test_propagation.cpp tests/test_clock_order.cpp
        LIBS clio::distributed)
    if(TARGET clio::log)
        clio_add_test(clio_distributed_export_tests SOURCES tests/test_distributed_export.cpp
            LIBS clio::distributed_export)
    endif()
endif()
