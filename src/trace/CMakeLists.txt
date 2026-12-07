# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

clio_add_module(clio_trace ALIAS clio::trace
    SOURCES tracer.cpp hooks.cpp
    PUBLIC_DEPS clio::log clio::core)

if(CLIO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    clio_add_test(clio_trace_tests
        SOURCES tests/test_trace.cpp tests/test_hooks.cpp tests/test_trace_disabled.cpp
                tests/test_trace_property.cpp
        LIBS clio::trace)

    # Elimination check: objects whose call sites are compiled out must not contain the trace
    # point names; the enabled control object must contain them (proves the scan works).
    add_library(clio_trace_elim_off OBJECT tests/elim_disabled_tu.cpp tests/elim_global_off_tu.cpp)
    target_link_libraries(clio_trace_elim_off PRIVATE clio::trace)
    add_library(clio_trace_elim_on OBJECT tests/elim_enabled_tu.cpp)
    target_link_libraries(clio_trace_elim_on PRIVATE clio::trace)
    add_test(NAME clio_trace_elimination_strings
        COMMAND ${CMAKE_COMMAND}
            "-DOFF_OBJECTS=$<TARGET_OBJECTS:clio_trace_elim_off>"
            "-DON_OBJECTS=$<TARGET_OBJECTS:clio_trace_elim_on>"
            -DMARKER=clio_elim_marker
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_no_strings.cmake)
endif()
