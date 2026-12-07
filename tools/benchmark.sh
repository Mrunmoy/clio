#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Host micro-benchmarks (Release). Build-machine numbers only; not target cycle counts.
set -euo pipefail
cd "$(dirname "$0")/.."
cmake -S . -B build/bench -G Ninja -DCMAKE_BUILD_TYPE=Release -DCLIO_BUILD_BENCHMARKS=ON \
    -DCLIO_BUILD_TESTS=OFF -DCLIO_BUILD_EXAMPLES=OFF >/dev/null
cmake --build build/bench --target clio_bench_core
build/bench/bench/clio_bench_core
