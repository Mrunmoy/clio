# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Integrity soak runner (tools/soak.sh drives long runs).
find_package(Threads REQUIRED)
add_executable(clio_soak soak.cpp)
target_link_libraries(clio_soak PRIVATE clio::log clio::buffer Threads::Threads)
clio_apply_warnings(clio_soak)
add_test(NAME clio_soak_smoke COMMAND clio_soak --ops 2000000 --producers 4 --ring 4096 --self-test 1)
set_tests_properties(clio_soak_smoke PROPERTIES LABELS soak TIMEOUT 600)
