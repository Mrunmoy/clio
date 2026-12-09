# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Host-runnable examples covering Clio's core capabilities.
# examples/14_rtos_integration/ holds RTOS reference wiring (real kernels run in tests/rtos/runtime/).
# examples/16_installed_consumer/ is a standalone project using find_package(clio REQUIRED).
# examples/qemu_acceptance/ is built separately for arm-none-eabi / QEMU.

set(_clio_example_targets "")

function(_clio_add_example name source)
    cmake_parse_arguments(ARG "" "" "LIBS" ${ARGN})
    add_executable(${name} "${source}")
    if(ARG_LIBS)
        target_link_libraries(${name} PRIVATE ${ARG_LIBS})
    endif()
    target_compile_features(${name} PRIVATE cxx_std_20)
    target_compile_options(${name} PRIVATE -Wall -Wextra -Werror)
    if(CLIO_ENABLE_SANITIZERS)
        target_compile_options(${name} PRIVATE -fno-sanitize=vptr)
    endif()
    if(CLIO_BUILD_TESTS AND CLIO_CAN_RUN_TESTS)
        add_test(NAME ${name} COMMAND $<TARGET_FILE:${name}>)
        set_tests_properties(${name} PROPERTIES LABELS "examples")
    endif()
    list(APPEND _clio_example_targets ${name})
    set(_clio_example_targets "${_clio_example_targets}" PARENT_SCOPE)
endfunction()

_clio_add_example(clio_example_01_minimal_logging
    01_minimal_logging/main.cpp
    LIBS clio::log clio::sinks)

_clio_add_example(clio_example_02_structured_deferred
    02_structured_deferred/main.cpp
    LIBS clio::log clio::sinks)

_clio_add_example(clio_example_03_filtering
    03_filtering/main.cpp
    LIBS clio::log clio::sinks)

# Example 04 compiles with CLIO_ENABLE=0 and links zero Clio runtime libraries.
set(_ex04_cfg_dir "${CMAKE_CURRENT_BINARY_DIR}/04_elimination_cfg")
file(MAKE_DIRECTORY "${_ex04_cfg_dir}")
file(WRITE "${_ex04_cfg_dir}/clio_generated_config.h"
    "// Generated for Example 04: complete compile-time elimination.\n"
    "#pragma once\n"
    "#define CLIO_ENABLE 0\n")
_clio_add_example(clio_example_04_elimination
    04_elimination/main.cpp)
target_include_directories(clio_example_04_elimination BEFORE PRIVATE
    "${_ex04_cfg_dir}"
    $<TARGET_PROPERTY:clio::core,INTERFACE_INCLUDE_DIRECTORIES>
    $<TARGET_PROPERTY:clio::log,INTERFACE_INCLUDE_DIRECTORIES>
    $<TARGET_PROPERTY:clio::trace,INTERFACE_INCLUDE_DIRECTORIES>
    $<TARGET_PROPERTY:clio::profile,INTERFACE_INCLUDE_DIRECTORIES>)

find_package(Threads REQUIRED)
_clio_add_example(clio_example_05_mpsc_priority
    05_mpsc_priority/main.cpp
    LIBS clio::log clio::sinks Threads::Threads)

_clio_add_example(clio_example_06_backpressure_loss
    06_backpressure_loss/main.cpp
    LIBS clio::log clio::sinks)

if(CLIO_BUILD_HOSTED AND TARGET clio::compat_posix_syslog_interpose AND TARGET clio::adapters_posix)
    _clio_add_example(clio_example_07_std_compat
        07_std_compat/main.cpp
        LIBS clio::compat_stdio clio::compat_iostream clio::compat_posix_syslog_interpose
             clio::adapters_posix clio::sinks)

    _clio_add_example(clio_example_08_transports_sinks
        08_transports_sinks/main.cpp
        LIBS clio::log clio::sinks clio::adapters_posix)
endif()

_clio_add_example(clio_example_09_tracing_distributed
    09_tracing_distributed/main.cpp
    LIBS clio::log clio::trace clio::distributed clio::distributed_export clio::sinks)

if(TARGET clio::profile_host)
    _clio_add_example(clio_example_10_metrics_profiling
        10_metrics_profiling/main.cpp
        LIBS clio::log clio::metrics clio::metrics_export clio::profile clio::profile_export
             clio::profile_host clio::sinks)
endif()

_clio_add_example(clio_example_11_flight_recorder
    11_flight_recorder/main.cpp
    LIBS clio::flight_recorder)

_clio_add_example(clio_example_12_crash_capture
    12_crash_capture/main.cpp
    LIBS clio::crash)

_clio_add_example(clio_example_13_persistent_journal
    13_persistent_journal/main.cpp
    LIBS clio::journal)

if(TARGET clio::profile_host)
    _clio_add_example(clio_example_15_continuous_daq
        15_continuous_daq/main.cpp
        LIBS clio::log clio::metrics clio::metrics_export clio::profile clio::profile_export
             clio::profile_host clio::flight_recorder clio::journal clio::sinks)
endif()

add_custom_target(examples DEPENDS ${_clio_example_targets})
