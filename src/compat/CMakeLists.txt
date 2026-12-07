# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Each bridge is its own opt-in library; linking one is what enables it.

clio_add_module(clio_compat_stdio ALIAS clio::compat_stdio
    SOURCES stdio_bridge.cpp
    PUBLIC_DEPS clio::log clio::core)

clio_add_module(clio_compat_iostream ALIAS clio::compat_iostream
    SOURCES iostream_bridge.cpp
    PUBLIC_DEPS clio::log clio::core)

# Standard names are compiled in only when the C library lacks <syslog.h> (newlib, picolibc).
clio_add_module(clio_compat_posix_syslog ALIAS clio::compat_posix_syslog
    SOURCES posix_syslog.cpp posix_syslog_names.cpp
    PUBLIC_DEPS clio::log clio::core)

# Hosted libc (glibc): explicit interposition of openlog/syslog/vsyslog/setlogmask/closelog
# (and glibc's __syslog_chk/__vsyslog_chk). Never linked unless the application asks for it.
if(CLIO_BUILD_HOSTED)
    clio_add_module(clio_compat_posix_syslog_interpose ALIAS clio::compat_posix_syslog_interpose
        HOSTED
        SOURCES posix_syslog_names.cpp
        PUBLIC_DEPS clio::compat_posix_syslog)
    target_compile_definitions(clio_compat_posix_syslog_interpose
        PRIVATE CLIO_COMPAT_INTERPOSE_SYSLOG=1)
endif()

clio_add_test(clio_compat_tests
    SOURCES tests/test_line_assembler.cpp tests/test_stdio.cpp tests/test_iostream.cpp
    LIBS clio::compat_stdio clio::compat_iostream clio::sinks)
if(TARGET clio_compat_tests)
    find_package(Threads REQUIRED)
    target_link_libraries(clio_compat_tests PRIVATE Threads::Threads)
endif()

if(TARGET clio_compat_posix_syslog_interpose)
    clio_add_test(clio_compat_posix_syslog_tests
        SOURCES tests/test_posix_syslog.cpp tests/posix_syslog_fortified.cpp
        LIBS clio::compat_posix_syslog_interpose clio::sinks)
    if(TARGET clio_compat_posix_syslog_tests)
        # One translation unit goes through glibc's _FORTIFY_SOURCE syslog wrappers.
        set_source_files_properties(tests/posix_syslog_fortified.cpp PROPERTIES
            COMPILE_OPTIONS "-O2;-U_FORTIFY_SOURCE;-D_FORTIFY_SOURCE=2")
    endif()
endif()

# Clio libraries are built with -fno-rtti; UBSan's vptr check needs RTTI for every polymorphic
# class it sees, so it is disabled for test code that uses the sink classes.
if(CLIO_ENABLE_SANITIZERS)
    foreach(_t clio_compat_tests clio_compat_posix_syslog_tests)
        if(TARGET ${_t})
            target_compile_options(${_t} PRIVATE -fno-sanitize=vptr)
        endif()
    endforeach()
endif()
