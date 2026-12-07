# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Install rules and the CMake package (find_package(clio)). Every library target is exported
# as clio::<module>. The installed package carries the clio_generated_config.h of the build
# that produced it: its module table and levels are fixed. Projects that want their own
# per-module configuration should consume Clio with add_subdirectory or FetchContent instead.

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

get_property(_clio_targets GLOBAL PROPERTY CLIO_EXPORT_TARGETS)
list(REMOVE_DUPLICATES _clio_targets)
foreach(_t IN LISTS _clio_targets)
    string(REGEX REPLACE "^clio_" "" _export "${_t}")
    set_target_properties(${_t} PROPERTIES EXPORT_NAME ${_export})
endforeach()
set_target_properties(clio_config PROPERTIES EXPORT_NAME config)
target_include_directories(clio_config INTERFACE $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

install(TARGETS clio_config ${_clio_targets}
    EXPORT clioTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES "${CMAKE_BINARY_DIR}/clio_generated/clio_generated_config.h"
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT clioTargets NAMESPACE clio:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/clio)
install(FILES
    "${CMAKE_CURRENT_LIST_DIR}/clio_dict.ld"
    "${CMAKE_CURRENT_LIST_DIR}/clio_dict_alloc.ld"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/clio)

file(WRITE "${CMAKE_BINARY_DIR}/clioConfig.cmake.in" [=[
@PACKAGE_INIT@
include(CMakeFindDependencyMacro)
if(@CLIO_BUILD_HOSTED@)
    find_dependency(Threads)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/clioTargets.cmake")
set(CLIO_DICT_LINKER_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/clio_dict.ld")
set(CLIO_DICT_ALLOC_LINKER_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/clio_dict_alloc.ld")
check_required_components(clio)
]=])
configure_package_config_file("${CMAKE_BINARY_DIR}/clioConfig.cmake.in"
    "${CMAKE_BINARY_DIR}/clioConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/clio)
write_basic_package_version_file("${CMAKE_BINARY_DIR}/clioConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMinorVersion)
install(FILES "${CMAKE_BINARY_DIR}/clioConfig.cmake" "${CMAKE_BINARY_DIR}/clioConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/clio)
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/clio)
