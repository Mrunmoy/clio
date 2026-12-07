# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

clio_add_module(clio_flight_recorder ALIAS clio::flight_recorder
    SOURCES recorder.cpp decode.cpp
    PUBLIC_DEPS clio::core)

clio_add_test(clio_flight_recorder_tests
    SOURCES tests/test_recorder.cpp tests/test_recovery.cpp tests/test_concurrency.cpp
    LIBS clio::flight_recorder)
if(TARGET clio_flight_recorder_tests)
    find_package(Threads REQUIRED)
    target_link_libraries(clio_flight_recorder_tests PRIVATE Threads::Threads)
endif()
