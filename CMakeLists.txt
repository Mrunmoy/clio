# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

cmake_minimum_required(VERSION 3.20)

project(clio
    VERSION 0.1.0
    DESCRIPTION "Embedded-first C++20 observability: logging, tracing, metrics, profiling, flight recording and crash diagnostics"
    LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CLIO_BUILD_TESTS "Build host unit and integration tests" ON)
option(CLIO_BUILD_EXAMPLES "Build examples" ON)
option(CLIO_BUILD_BENCHMARKS "Build benchmarks" OFF)
option(CLIO_BUILD_HOSTED "Build hosted adapters (POSIX, iostream, Linux transports)" ON)
option(CLIO_ENABLE_SANITIZERS "Build with ASan and UBSan" OFF)
option(CLIO_ENABLE_TSAN "Build with ThreadSanitizer" OFF)
option(CLIO_ENABLE_LIBFUZZER "Build libFuzzer targets (Clang)" OFF)
option(CLIO_ENABLE_COVERAGE "Build with coverage instrumentation" OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(clio)
include(ClioConfigure)

if(CMAKE_SYSTEM_NAME STREQUAL "Generic")
    set(CLIO_BUILD_HOSTED OFF)
endif()

# Tests run on the build machine, or under an emulator for hosted cross targets
# (cmake/toolchains/aarch64-linux-gnu.cmake sets qemu-aarch64).
if(NOT CMAKE_CROSSCOMPILING OR (CMAKE_CROSSCOMPILING_EMULATOR AND NOT CMAKE_SYSTEM_NAME STREQUAL "Generic"))
    set(CLIO_CAN_RUN_TESTS ON)
else()
    set(CLIO_CAN_RUN_TESTS OFF)
endif()

if(CLIO_ENABLE_SANITIZERS AND NOT CMAKE_CROSSCOMPILING)
    add_compile_options(-fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()
if(CLIO_ENABLE_TSAN AND NOT CMAKE_CROSSCOMPILING)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    # TSan does not model std::atomic_thread_fence (used by the profiler's seqlock); GCC warns.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-Wno-tsan)
    endif()
    add_link_options(-fsanitize=thread)
endif()
if(CLIO_ENABLE_LIBFUZZER AND NOT CMAKE_CROSSCOMPILING)
    # Instrument the libraries under test for coverage feedback and sanitizers; the fuzzer
    # targets add -fsanitize=fuzzer (with the libFuzzer main) themselves.
    add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize=vptr)
    add_link_options(-fsanitize=fuzzer-no-link,address,undefined)
endif()
if(CLIO_ENABLE_COVERAGE AND NOT CMAKE_CROSSCOMPILING)
    add_compile_options(--coverage)
    add_link_options(--coverage)
endif()

if(CLIO_ENABLE_LIBFUZZER AND NOT CMAKE_CROSSCOMPILING)
    enable_testing()
endif()
if(CLIO_BUILD_TESTS AND CLIO_CAN_RUN_TESTS)
    enable_testing()
    include(GoogleTest)
    find_package(GTest QUIET)
    if(NOT GTest_FOUND)
        include(FetchContent)
        FetchContent_Declare(googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG v1.14.0
            GIT_SHALLOW TRUE)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
    endif()
endif()

# Library modules in dependency order. Each is an independently linkable target.
set(CLIO_MODULE_DIRS core buffer log sinks trace metrics profile distributed flight_recorder
    crash journal syslog compat adapters)
set(CLIO_MODULE_FILTER "" CACHE STRING "Optional subset of src/ module directories to build")
if(CLIO_MODULE_FILTER)
    set(CLIO_MODULE_DIRS ${CLIO_MODULE_FILTER})
endif()
foreach(_m IN LISTS CLIO_MODULE_DIRS)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/${_m}/CMakeLists.txt")
        add_subdirectory(src/${_m})
    endif()
endforeach()

if(CLIO_BUILD_TESTS AND CLIO_CAN_RUN_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()
if(CLIO_BUILD_TESTS AND CLIO_CAN_RUN_TESTS AND CLIO_BUILD_HOSTED AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/soak/CMakeLists.txt")
    add_subdirectory(tools/soak)
endif()
if(CLIO_BUILD_EXAMPLES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/CMakeLists.txt")
    add_subdirectory(examples)
endif()
if(CLIO_ENABLE_LIBFUZZER AND NOT CMAKE_CROSSCOMPILING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/CMakeLists.txt")
    add_subdirectory(fuzz)
endif()
if(CLIO_BUILD_BENCHMARKS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bench/CMakeLists.txt")
    add_subdirectory(bench)
endif()

include(ClioInstall OPTIONAL)
