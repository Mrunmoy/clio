# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Registry and handles: no logging dependency.
clio_add_module(clio_metrics ALIAS clio::metrics
    SOURCES registry.cpp
    PUBLIC_DEPS clio::core)

# Optional Metric record export through clio::log.
if(TARGET clio::log)
    clio_add_module(clio_metrics_export ALIAS clio::metrics_export
        SOURCES export.cpp
        PUBLIC_DEPS clio::metrics clio::log)
endif()

if(CLIO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    clio_add_test(clio_metrics_tests
        SOURCES tests/test_registry.cpp tests/test_metrics_property.cpp
                tests/test_metrics_macros.cpp tests/test_metrics_disabled.cpp
        LIBS clio::metrics)
    if(TARGET clio::log)
        clio_add_test(clio_metrics_export_tests SOURCES tests/test_export.cpp
            LIBS clio::metrics_export)
    endif()
endif()
