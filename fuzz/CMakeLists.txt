# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# libFuzzer targets for every on-device and host-side decoder written in C++. Requires Clang.
# Build: cmake --preset host-fuzz && cmake --build --preset host-fuzz; run: tools/fuzz.sh.

set(_clio_fuzz_flags -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined)

function(clio_add_fuzzer name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE ${ARGN})
    target_compile_options(${name} PRIVATE ${_clio_fuzz_flags} -g -O1)
    target_link_options(${name} PRIVATE ${_clio_fuzz_flags})
    # Smoke run so `ctest -L fuzz` exercises every target briefly.
    add_test(NAME ${name}_smoke COMMAND ${name} -runs=20000 -max_len=4096)
    set_tests_properties(${name}_smoke PROPERTIES LABELS fuzz TIMEOUT 300)
endfunction()

clio_add_fuzzer(clio_fuzz_wire cpp/fuzz_wire.cpp clio::core)
clio_add_fuzzer(clio_fuzz_syslog cpp/fuzz_syslog.cpp clio::syslog)
clio_add_fuzzer(clio_fuzz_w3c cpp/fuzz_w3c.cpp clio::distributed)
clio_add_fuzzer(clio_fuzz_flight_region cpp/fuzz_flight_region.cpp clio::flight_recorder)
clio_add_fuzzer(clio_fuzz_journal_mount cpp/fuzz_journal_mount.cpp clio::journal)
if(TARGET clio_crash_fuzz_parse)
    add_test(NAME clio_crash_fuzz_parse_smoke COMMAND clio_crash_fuzz_parse -runs=20000 -max_len=4096)
    set_tests_properties(clio_crash_fuzz_parse_smoke PROPERTIES LABELS fuzz TIMEOUT 300)
endif()
