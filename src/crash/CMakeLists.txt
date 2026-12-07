# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Portable core: record format, store, capture engine, text output, decode tables and the
# portable halves of the Cortex-M and ARMv7-A adapters (host-testable).
clio_add_module(clio_crash ALIAS clio::crash
    SOURCES record.cpp decode.cpp memory.cpp store.cpp capture.cpp output.cpp cortex_m.cpp
            armv7a.cpp
    PUBLIC_DEPS clio::core)

# Target glue (assembly entry stubs + SCB / CP15 reads) is optional and only built for a matching
# cross target: -DCLIO_CRASH_ARCH=armv7m | armv6m | armv7a.
set(CLIO_CRASH_ARCH "" CACHE STRING "Crash capture entry stubs to build: armv7m, armv6m, armv7a")
if(CLIO_CRASH_ARCH STREQUAL "armv7m")
    clio_add_module(clio_crash_arch ALIAS clio::crash_arch
        SOURCES arch/cortex_m_target.cpp arch/armv7m_entry.S PUBLIC_DEPS clio::crash)
elseif(CLIO_CRASH_ARCH STREQUAL "armv6m")
    clio_add_module(clio_crash_arch ALIAS clio::crash_arch
        SOURCES arch/cortex_m_target.cpp arch/armv6m_entry.S PUBLIC_DEPS clio::crash)
elseif(CLIO_CRASH_ARCH STREQUAL "armv7a")
    clio_add_module(clio_crash_arch ALIAS clio::crash_arch
        SOURCES arch/armv7a_target.cpp arch/armv7a_entry.S PUBLIC_DEPS clio::crash)
endif()

if(CLIO_BUILD_HOSTED AND UNIX)
    clio_add_module(clio_crash_posix ALIAS clio::crash_posix HOSTED
        SOURCES posix.cpp
        PUBLIC_DEPS clio::crash)
endif()

clio_add_test(clio_crash_tests
    SOURCES tests/test_record.cpp tests/test_store.cpp tests/test_capture.cpp
            tests/test_cortex_m.cpp tests/test_armv7a.cpp tests/test_output.cpp
    LIBS clio::crash)
if(TARGET clio_crash_posix)
    clio_add_test(clio_crash_posix_tests SOURCES tests/test_posix.cpp LIBS clio::crash_posix)
endif()

if(CLIO_ENABLE_LIBFUZZER AND NOT CMAKE_CROSSCOMPILING)
    add_executable(clio_crash_fuzz_parse tests/fuzz_parse.cpp)
    target_link_libraries(clio_crash_fuzz_parse PRIVATE clio::crash)
    target_compile_options(clio_crash_fuzz_parse PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_options(clio_crash_fuzz_parse PRIVATE -fsanitize=fuzzer,address,undefined)
endif()
