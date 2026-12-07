# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Embedded acceptance firmware for QEMU mps2-an386 (Cortex-M4F). Consumes Clio as a subproject,
# exactly as an application would. Configure with
#   cmake -S examples/qemu_acceptance -B build/qemu-acc -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/arm-cortex-m4.cmake [-DCLIO_PROFILE=release-silent]

cmake_minimum_required(VERSION 3.20)
project(clio_qemu_acceptance C CXX ASM)

set(CLIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CLIO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../.. clio)

add_executable(acceptance main.cpp board.cpp)
target_compile_options(acceptance PRIVATE -Wall -Wextra -Werror -fstack-usage)
target_link_options(acceptance PRIVATE
    -nostartfiles --specs=nosys.specs -Wl,--gc-sections
    -T${CMAKE_CURRENT_SOURCE_DIR}/link.ld
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/acceptance.map
    -Wl,--wrap=malloc -Wl,--wrap=_malloc_r -Wl,--wrap=calloc -Wl,--wrap=realloc)
set_target_properties(acceptance PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/link.ld)
target_link_options(acceptance PRIVATE -Wl,--build-id=sha1)
target_link_libraries(acceptance PRIVATE clio::config)
# The same libraries in every configuration: with instrumentation compiled out nothing references
# them, so no archive member is linked (checked by run.sh).
target_link_libraries(acceptance PRIVATE clio::log clio::sinks clio::compat_stdio
    clio::compat_posix_syslog)

clio_register_module(NAME storage LEVEL DEBUG TARGET acceptance)
clio_register_module(NAME network LEVEL ERROR)
