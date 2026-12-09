# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Real Zephyr RTOS runtime qualification test (qemu_cortex_m3 or native_sim).
# Links Clio's real clio/adapters/rtos/zephyr.hpp with the actual Zephyr kernel.

cmake_minimum_required(VERSION 3.20)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(clio_zephyr_runtime LANGUAGES C CXX)

get_filename_component(CLIO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)

target_include_directories(app PRIVATE
    ${CLIO_ROOT}/src/core/include
    ${CLIO_ROOT}/src/buffer/include
    ${CLIO_ROOT}/src/log/include
    ${CLIO_ROOT}/src/trace/include
    ${CLIO_ROOT}/src/flight_recorder/include
    ${CLIO_ROOT}/src/adapters/include
)

target_sources(app PRIVATE
    src/main.cpp
    ${CLIO_ROOT}/src/core/core.cpp
    ${CLIO_ROOT}/src/core/wire.cpp
    ${CLIO_ROOT}/src/log/logger.cpp
    ${CLIO_ROOT}/src/trace/tracer.cpp
    ${CLIO_ROOT}/src/trace/hooks.cpp
    ${CLIO_ROOT}/src/flight_recorder/recorder.cpp
    ${CLIO_ROOT}/src/flight_recorder/decode.cpp
)
if(CONFIG_ARM)
    target_sources(app PRIVATE ${CLIO_ROOT}/src/core/arch/armv6m_atomics.c)
    set_source_files_properties(${CLIO_ROOT}/src/core/arch/armv6m_atomics.c
        PROPERTIES COMPILE_DEFINITIONS CLIO_ATOMIC64_ONLY=1)
endif()
