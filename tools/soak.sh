#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Integrity soak: a fixed-count run, then a timed endurance run, under Release and ASan.
#   tools/soak.sh [ops=100000000] [seconds=3600]
# Logs go to build/soak-logs/. Exit status is non-zero on any integrity failure.
set -euo pipefail
cd "$(dirname "$0")/.."
ops=${1:-100000000}
secs=${2:-3600}
mkdir -p build/soak-logs
cmake --preset host-release >/dev/null && cmake --build --preset host-release --target clio_soak
soak=build/host-release/tools/soak/clio_soak
rc=0
"$soak" --ops "$ops" --producers 3 --ring 1048576 | tee build/soak-logs/ops-release.log || rc=1
"$soak" --ops "$ops" --producers 8 --ring 4096 | tee build/soak-logs/ops-contended.log || rc=1
"$soak" --seconds "$secs" --producers 4 --ring 65536 | tee build/soak-logs/timed-release.log || rc=1
cmake --preset host-sanitizers >/dev/null && cmake --build --preset host-sanitizers --target clio_soak
build/host-sanitizers/tools/soak/clio_soak --ops $((ops / 10)) --producers 4 --ring 16384 \
    | tee build/soak-logs/ops-asan.log || rc=1
exit $rc
