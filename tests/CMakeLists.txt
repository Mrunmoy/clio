# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Module configuration used by Clio's own test binaries.
if(PROJECT_IS_TOP_LEVEL)
    clio_register_module(NAME storage LEVEL DEBUG)
    clio_register_module(NAME network LEVEL ERROR TRACE OFF)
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
