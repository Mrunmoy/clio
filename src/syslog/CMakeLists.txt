# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

clio_add_module(clio_syslog ALIAS clio::syslog
    SOURCES rfc5424.cpp parser.cpp syslog_sink.cpp
    PUBLIC_DEPS clio::sinks clio::core)

clio_add_test(clio_syslog_tests
    SOURCES tests/test_rfc5424.cpp tests/test_parser.cpp tests/test_rate_limiter.cpp
            tests/test_syslog_sink.cpp
    LIBS clio::syslog clio::log)

# Clio libraries are built with -fno-rtti; UBSan's vptr check needs RTTI for every polymorphic
# class it sees, so it is disabled for test code that uses the sink classes.
if(CLIO_ENABLE_SANITIZERS)
    foreach(_t clio_syslog_tests)
        if(TARGET ${_t})
            target_compile_options(${_t} PRIVATE -fno-sanitize=vptr)
        endif()
    endforeach()
endif()
