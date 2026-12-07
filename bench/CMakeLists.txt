# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

add_executable(clio_bench_core bench_core.cpp)
target_link_libraries(clio_bench_core PRIVATE clio::log clio::buffer)
