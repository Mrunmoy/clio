# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Integrity soak & realistic workload qualification runner (tools/soak.sh drives long runs).
find_package(Threads REQUIRED)
add_executable(clio_soak soak.cpp)
target_link_libraries(clio_soak PRIVATE
    clio::log
    clio::buffer
    clio::sinks
    clio::flight_recorder
    clio::journal
    clio::metrics
    clio::metrics_export
    clio::profile
    clio::profile_export
    clio::profile_host
    Threads::Threads)
clio_apply_warnings(clio_soak)

add_test(NAME clio_soak_smoke
    COMMAND clio_soak --workload overload --ops 500000 --producers 4 --ring 4096 --self-test 1 --seed 42)
set_tests_properties(clio_soak_smoke PROPERTIES LABELS soak TIMEOUT 600)

add_test(NAME clio_soak_loss_free
    COMMAND clio_soak --workload loss-free --ops 4000 --producers 2 --ring 65536 --seed 101)
set_tests_properties(clio_soak_loss_free PROPERTIES LABELS soak TIMEOUT 600)

add_test(NAME clio_soak_bursty
    COMMAND clio_soak --workload bursty --ops 20000 --producers 4 --ring 4096 --seed 202)
set_tests_properties(clio_soak_bursty PROPERTIES LABELS soak TIMEOUT 600)

add_test(NAME clio_soak_mixed_priority
    COMMAND clio_soak --workload mixed-priority --ops 40000 --producers 4 --ring 4096 --seed 303)
set_tests_properties(clio_soak_mixed_priority PROPERTIES LABELS soak TIMEOUT 600)

add_test(NAME clio_soak_stalled_consumer
    COMMAND clio_soak --workload stalled-consumer --ops 40000 --producers 4 --ring 4096 --seed 404)
set_tests_properties(clio_soak_stalled_consumer PROPERTIES LABELS soak TIMEOUT 600)

add_test(NAME clio_soak_multi_subsystem
    COMMAND clio_soak --workload multi-subsystem --ops 10000 --producers 4 --ring 16384 --seed 505)
set_tests_properties(clio_soak_multi_subsystem PROPERTIES LABELS soak TIMEOUT 600)
