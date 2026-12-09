# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

cmake_minimum_required(VERSION 3.20)
project(clio_installed_consumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(clio REQUIRED)

add_executable(clio_installed_consumer main.cpp)
target_link_libraries(clio_installed_consumer PRIVATE
    clio::log
    clio::sinks
    clio::metrics
)
target_compile_options(clio_installed_consumer PRIVATE -Wall -Wextra -Werror)
