# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Internal helpers for Clio library targets.

include_guard(GLOBAL)

function(clio_apply_warnings target)
    target_compile_options(${target} PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror)
endfunction()

function(clio_apply_embedded_flags target)
    target_compile_options(${target} PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-threadsafe-statics>
        -ffunction-sections -fdata-sections)
endfunction()

# clio_add_module(<name> ALIAS clio::<x> [INTERFACE] SOURCES ... PUBLIC_DEPS ... PRIVATE_DEPS ...)
function(clio_add_module name)
    cmake_parse_arguments(ARG "INTERFACE;HOSTED" "ALIAS" "SOURCES;PUBLIC_DEPS;PRIVATE_DEPS" ${ARGN})
    set(_inc "${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(ARG_INTERFACE)
        add_library(${name} INTERFACE)
        target_include_directories(${name} INTERFACE
            $<BUILD_INTERFACE:${_inc}> $<INSTALL_INTERFACE:include>)
        target_compile_features(${name} INTERFACE cxx_std_20)
        target_link_libraries(${name} INTERFACE ${ARG_PUBLIC_DEPS})
    else()
        add_library(${name} STATIC ${ARG_SOURCES})
        target_include_directories(${name} PUBLIC
            $<BUILD_INTERFACE:${_inc}> $<INSTALL_INTERFACE:include>)
        target_compile_features(${name} PUBLIC cxx_std_20)
        clio_apply_warnings(${name})
        if(NOT ARG_HOSTED)
            clio_apply_embedded_flags(${name})
            set_property(GLOBAL APPEND PROPERTY CLIO_CORE_LIBRARY_TARGETS ${name})
        endif()
        target_link_libraries(${name} PUBLIC ${ARG_PUBLIC_DEPS} PRIVATE ${ARG_PRIVATE_DEPS})
        set_target_properties(${name} PROPERTIES OUTPUT_NAME ${name})
    endif()
    set_property(GLOBAL APPEND PROPERTY CLIO_EXPORT_TARGETS ${name})
    if(EXISTS "${_inc}")
        install(DIRECTORY "${_inc}/" DESTINATION include)
    endif()
    add_library(${ARG_ALIAS} ALIAS ${name})
endfunction()

# clio_add_test(<name> SOURCES ... LIBS ...)
function(clio_add_test name)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS" ${ARGN})
    if(NOT CLIO_BUILD_TESTS OR NOT CLIO_CAN_RUN_TESTS)
        return()
    endif()
    add_executable(${name} ${ARG_SOURCES})
    target_link_libraries(${name} PRIVATE ${ARG_LIBS} GTest::gtest_main)
    target_compile_options(${name} PRIVATE -Wall -Wextra -Werror)
    if(CMAKE_CROSSCOMPILING_EMULATOR)
        gtest_discover_tests(${name} DISCOVERY_TIMEOUT 120 PROPERTIES ENVIRONMENT CLIO_EMULATED=1)
    else()
        gtest_discover_tests(${name} DISCOVERY_TIMEOUT 60)
    endif()
endfunction()
