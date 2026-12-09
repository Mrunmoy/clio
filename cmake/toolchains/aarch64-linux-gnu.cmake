# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Linux AArch64 cross build; tests run under qemu-aarch64 user-mode emulation.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

find_program(_CLIO_A64_CC NAMES aarch64-linux-gnu-gcc aarch64-unknown-linux-gnu-gcc)
find_program(_CLIO_A64_CXX NAMES aarch64-linux-gnu-g++ aarch64-unknown-linux-gnu-g++)
if(_CLIO_A64_CC AND _CLIO_A64_CXX)
    set(CMAKE_C_COMPILER "${_CLIO_A64_CC}")
    set(CMAKE_CXX_COMPILER "${_CLIO_A64_CXX}")
else()
    set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
    set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)
endif()

if(EXISTS "/usr/aarch64-linux-gnu")
    set(CMAKE_CROSSCOMPILING_EMULATOR qemu-aarch64;-L;/usr/aarch64-linux-gnu)
    set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
else()
    set(CMAKE_CROSSCOMPILING_EMULATOR qemu-aarch64)
endif()
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
