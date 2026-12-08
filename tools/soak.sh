#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Integrity soak & realistic workload qualification under Release and ASan.
#   tools/soak.sh [ops=100000000] [seconds=3600] [seed=42]
# Logs go to build/soak-logs/. Exit status is non-zero on any integrity failure.
set -euo pipefail
cd "$(dirname "$0")/.."
ops=${1:-100000000}
secs=${2:-3600}
seed=${3:-42}
mkdir -p build/soak-logs
cmake --preset host-release >/dev/null && cmake --build --preset host-release --target clio_soak
soak=build/host-release/tools/soak/clio_soak
rc=0
"$soak" --workload overload --ops "$ops" --producers 3 --ring 1048576 --seed "$seed" | tee build/soak-logs/ops-release.log || rc=1
"$soak" --workload overload --ops "$ops" --producers 8 --ring 4096 --seed "$seed" | tee build/soak-logs/ops-contended.log || rc=1
"$soak" --workload loss-free --ops 100000 --producers 4 --ring 65536 --seed "$seed" | tee build/soak-logs/loss-free-release.log || rc=1
"$soak" --workload bursty --ops 200000 --producers 4 --ring 4096 --seed "$seed" | tee build/soak-logs/bursty-release.log || rc=1
"$soak" --workload mixed-priority --ops 500000 --producers 4 --ring 4096 --seed "$seed" | tee build/soak-logs/mixed-priority-release.log || rc=1
"$soak" --workload stalled-consumer --ops 500000 --producers 4 --ring 4096 --seed "$seed" | tee build/soak-logs/stalled-consumer-release.log || rc=1
"$soak" --workload multi-subsystem --ops 100000 --producers 4 --ring 16384 --seed "$seed" | tee build/soak-logs/multi-subsystem-release.log || rc=1
"$soak" --workload overload --seconds "$secs" --producers 4 --ring 65536 --seed "$seed" | tee build/soak-logs/timed-release.log || rc=1
cmake --preset host-sanitizers >/dev/null && cmake --build --preset host-sanitizers --target clio_soak
build/host-sanitizers/tools/soak/clio_soak --workload overload --ops $((ops / 10)) --producers 4 --ring 16384 --seed "$seed" \
    | tee build/soak-logs/ops-asan.log || rc=1
exit $rc
