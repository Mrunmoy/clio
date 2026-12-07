# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Consumer of an installed Clio: tools/package.sh installs Clio to a prefix and builds this.
cmake_minimum_required(VERSION 3.20)
project(clio_consumer CXX)
find_package(clio 0.1 REQUIRED)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE clio::log clio::sinks)
