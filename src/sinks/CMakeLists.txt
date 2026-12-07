# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

clio_add_module(clio_sinks ALIAS clio::sinks
    SOURCES dispatcher.cpp frame_queue.cpp memory_sink.cpp stream_sink.cpp dictionary.cpp
            text_format.cpp
    PUBLIC_DEPS clio::buffer clio::core)

clio_add_test(clio_sinks_tests
    SOURCES tests/test_frame_queue.cpp tests/test_dispatcher.cpp tests/test_stream_sink.cpp
            tests/test_text.cpp
    LIBS clio::sinks clio::log)
if(TARGET clio_sinks_tests)
    find_package(Threads REQUIRED)
    target_link_libraries(clio_sinks_tests PRIVATE Threads::Threads)
endif()

clio_add_test(clio_sinks_nodict_tests SOURCES tests/test_nodict.cpp LIBS clio::sinks)

# Clio libraries are built with -fno-rtti; UBSan's vptr check needs RTTI for every polymorphic
# class it sees, so it is disabled for test code that uses the sink classes.
if(CLIO_ENABLE_SANITIZERS)
    foreach(_t clio_sinks_tests clio_sinks_nodict_tests)
        if(TARGET ${_t})
            target_compile_options(${_t} PRIVATE -fno-sanitize=vptr)
        endif()
    endforeach()
endif()
