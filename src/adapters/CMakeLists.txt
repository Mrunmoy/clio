# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

clio_add_module(clio_adapters_rtos ALIAS clio::adapters_rtos INTERFACE
    PUBLIC_DEPS clio::core clio::trace)

if(NOT CLIO_BUILD_HOSTED OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()

clio_add_module(clio_adapters_posix ALIAS clio::adapters_posix HOSTED
    SOURCES posix_socket.cpp
    PUBLIC_DEPS clio::sinks clio::core)

clio_add_test(clio_adapters_tests SOURCES tests/test_posix_socket.cpp
    LIBS clio::adapters_posix clio::log)

# RFC 5424 interoperability check against a real rsyslogd (tests/interop/syslog/run.sh).
if(CLIO_BUILD_TESTS AND CLIO_CAN_RUN_TESTS AND TARGET clio::syslog AND TARGET clio::log)
    add_executable(clio_syslog_interop_sender
        ${PROJECT_SOURCE_DIR}/tests/interop/syslog/sender.cpp)
    target_link_libraries(clio_syslog_interop_sender PRIVATE clio::adapters_posix clio::syslog
        clio::log)
    clio_apply_warnings(clio_syslog_interop_sender)
    find_program(CLIO_RSYSLOGD rsyslogd PATHS /usr/sbin /sbin)
    if(CLIO_RSYSLOGD AND NOT CMAKE_CROSSCOMPILING)
        add_test(NAME clio_syslog_rsyslog_interop
            COMMAND ${PROJECT_SOURCE_DIR}/tests/interop/syslog/run.sh
                    $<TARGET_FILE:clio_syslog_interop_sender>)
        set_tests_properties(clio_syslog_rsyslog_interop PROPERTIES TIMEOUT 60)
    endif()
endif()

# Clio libraries are built with -fno-rtti; UBSan's vptr check needs RTTI for every polymorphic
# class it sees, so it is disabled for test code that uses the sink classes.
if(CLIO_ENABLE_SANITIZERS)
    foreach(_t clio_adapters_posix clio_adapters_tests clio_syslog_interop_sender)
        if(TARGET ${_t})
            target_compile_options(${_t} PRIVATE -fno-sanitize=vptr)
        endif()
    endforeach()
endif()
