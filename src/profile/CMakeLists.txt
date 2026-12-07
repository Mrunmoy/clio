# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Profiler, scopes, periodic and utilisation monitors. The DWT (ARMv7-M/ARMv8-M) and PMCCNTR
# (ARMv7-A) adapters are header-only and compile to nothing on other architectures.
clio_add_module(clio_profile ALIAS clio::profile
    SOURCES profiler.cpp scope.cpp
    PUBLIC_DEPS clio::core)

# Optional Profile record export through clio::log.
if(TARGET clio::log)
    clio_add_module(clio_profile_export ALIAS clio::profile_export
        SOURCES export.cpp
        PUBLIC_DEPS clio::profile clio::log)
endif()

if(CLIO_BUILD_HOSTED)
    clio_add_module(clio_profile_host ALIAS clio::profile_host HOSTED
        SOURCES host_clock.cpp
        PUBLIC_DEPS clio::profile)
endif()

if(CLIO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    clio_add_test(clio_profile_tests
        SOURCES tests/test_profiler.cpp tests/test_profile_property.cpp
                tests/test_profile_macros.cpp tests/test_profile_disabled.cpp
                tests/test_monitors.cpp
        LIBS clio::profile)
    if(TARGET clio::log)
        clio_add_test(clio_profile_export_tests SOURCES tests/test_profile_export.cpp
            LIBS clio::profile_export)
    endif()
    if(CLIO_BUILD_HOSTED)
        clio_add_test(clio_profile_host_tests SOURCES tests/test_host_clock.cpp
            LIBS clio::profile_host)
    endif()
endif()
