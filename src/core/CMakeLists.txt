# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# ARMv6-M has no exclusive-access instructions: std::atomic read-modify-write operations become
# __atomic_* library calls. This provides them by masking interrupts (single core only).
option(CLIO_ARMV6M_ATOMICS "Provide __atomic_* functions for single-core ARMv6-M" OFF)
option(CLIO_CORTEXM_ATOMIC64
    "Provide 64-bit __atomic_*_8 functions via PRIMASK for single-core Cortex-M3/M4/M7" OFF)
option(CLIO_MULTICORE "Target has multiple cores sharing Clio memory" OFF)

if(CLIO_ARMV6M_ATOMICS OR CLIO_CORTEXM_ATOMIC64)
    if(CLIO_MULTICORE)
        message(FATAL_ERROR
            "PRIMASK atomics (CLIO_ARMV6M_ATOMICS / CLIO_CORTEXM_ATOMIC64) are restricted to "
            "single-core Cortex-M targets. Disable them when CLIO_MULTICORE=ON and supply "
            "hardware-spinlock __atomic_* implementations.")
    endif()
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Generic" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
        message(FATAL_ERROR
            "PRIMASK atomics (CLIO_ARMV6M_ATOMICS / CLIO_CORTEXM_ATOMIC64) require a bare-metal "
            "ARM Cortex-M toolchain (CMAKE_SYSTEM_NAME=Generic, CMAKE_SYSTEM_PROCESSOR=arm).")
    endif()
endif()

if(CLIO_ARMV6M_ATOMICS)
    clio_add_module(clio_armv6m_atomics ALIAS clio::armv6m_atomics
        SOURCES arch/armv6m_atomics.c)
    set(_clio_core_extra clio::armv6m_atomics)
elseif(CLIO_CORTEXM_ATOMIC64)
    clio_add_module(clio_cortexm_atomic64 ALIAS clio::cortexm_atomic64
        SOURCES arch/armv6m_atomics.c)
    target_compile_definitions(clio_cortexm_atomic64 PRIVATE CLIO_ATOMIC64_ONLY=1)
    set(_clio_core_extra clio::cortexm_atomic64)
endif()

clio_add_module(clio_core ALIAS clio::core
    SOURCES core.cpp wire.cpp
    PUBLIC_DEPS clio::config ${_clio_core_extra})

clio_add_test(clio_core_tests SOURCES tests/test_wire.cpp tests/test_core.cpp LIBS clio::core)
