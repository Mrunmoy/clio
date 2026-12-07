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

# Static allocation verification and footprint targets over CLIO_CORE_LIBRARY_TARGETS.
# Deferred until the end of the project's top-level CMakeLists.txt so all core modules are registered.
function(_clio_register_analysis_targets)
    if(TARGET clio_verify_no_alloc)
        return()
    endif()
    get_property(_clio_libs GLOBAL PROPERTY CLIO_CORE_LIBRARY_TARGETS)
    if(NOT _clio_libs)
        return()
    endif()

    set(_lib_files "")
    set(_no_alloc_libs "")
    set(_no_alloc_files "")
    foreach(_lib IN LISTS _clio_libs)
        list(APPEND _lib_files "$<TARGET_FILE:${_lib}>")
        # clio_compat_iostream is an opt-in hosted/full-newlib bridge inheriting from
        # std::streambuf, whose virtual deleting destructor references operator delete in its vtable.
        if(NOT _lib STREQUAL "clio_compat_iostream")
            list(APPEND _no_alloc_libs "${_lib}")
            list(APPEND _no_alloc_files "$<TARGET_FILE:${_lib}>")
        endif()
    endforeach()

    set(_nm_args "")
    if(CMAKE_NM)
        list(APPEND _nm_args --nm "${CMAKE_NM}")
    endif()

    set(_size_args "")
    if(CMAKE_SIZE)
        list(APPEND _size_args --size "${CMAKE_SIZE}")
    endif()
    if(CMAKE_SYSTEM_PROCESSOR)
        list(APPEND _size_args --arch "${CMAKE_SYSTEM_PROCESSOR}")
    endif()

    add_custom_target(clio_verify_no_alloc
        COMMAND python3 "${PROJECT_SOURCE_DIR}/tools/check_no_alloc.py" ${_nm_args} ${_no_alloc_files}
        DEPENDS ${_no_alloc_libs}
        COMMENT "Verifying zero dynamic allocation / exception / RTTI symbols in Clio core libraries"
    )

    add_custom_target(clio_report_footprint
        COMMAND python3 "${PROJECT_SOURCE_DIR}/tools/report_footprint.py" ${_size_args} ${_lib_files}
        DEPENDS ${_clio_libs}
        COMMENT "Reporting static code and RAM footprint for Clio core libraries"
    )

    if(CLIO_BUILD_TESTS AND CLIO_CAN_RUN_TESTS AND NOT CMAKE_CROSSCOMPILING)
        add_test(
            NAME clio_no_dynamic_allocation
            COMMAND python3 "${PROJECT_SOURCE_DIR}/tools/check_no_alloc.py" ${_nm_args} ${_no_alloc_files}
        )
    endif()
endfunction()

cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}" CALL _clio_register_analysis_targets)
