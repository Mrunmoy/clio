# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Module configuration used by Clio's own test binaries.
if(PROJECT_IS_TOP_LEVEL)
    clio_register_module(NAME storage LEVEL DEBUG)
    clio_register_module(NAME network LEVEL ERROR TRACE OFF)
endif()

# RTOS adapter compile checks and concurrency qualification tests.
if(TARGET clio::adapters_rtos AND TARGET clio::log AND TARGET clio::trace
   AND TARGET clio::flight_recorder)
    clio_add_test(clio_rtos_tests
        SOURCES
            rtos/test_rtos_adapters.cpp
            rtos/test_rtos_concurrency.cpp
        LIBS
            clio::adapters_rtos
            clio::core
            clio::buffer
            clio::log
            clio::trace
            clio::flight_recorder)
    if(TARGET clio_rtos_tests)
        target_include_directories(clio_rtos_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/rtos/mocks)
        find_package(Threads REQUIRED)
        target_link_libraries(clio_rtos_tests PRIVATE Threads::Threads)
    endif()
endif()

# Compile-time elimination acceptance (docs/ELIMINATION.md): builds baseline and Clio variants
# with the host compilers (and arm-none-eabi when present) and compares generated code.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME clio_elimination
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/elimination/check.py
                     --out ${CMAKE_BINARY_DIR}/elimination
                     --json ${CMAKE_BINARY_DIR}/elimination.json)
    set_tests_properties(clio_elimination PROPERTIES LABELS "elimination" TIMEOUT 600)
endif()
