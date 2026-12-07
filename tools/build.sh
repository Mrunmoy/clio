#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Configure, build and (where the preset has tests) test one or more CMake presets.
#   tools/build.sh                     host-debug
#   tools/build.sh host-sanitizers host-tsan aarch64-linux
#   tools/build.sh --all               every preset in CMakePresets.json
#   tools/build.sh --no-test arm-cortex-m4
set -euo pipefail
cd "$(dirname "$0")/.."

run_tests=1
presets=()
for a in "$@"; do
    case "$a" in
        --no-test) run_tests=0 ;;
        --all) mapfile -t presets < <(cmake --list-presets 2>/dev/null | sed -n 's/^  "\([^"]*\)".*/\1/p') ;;
        -h|--help) sed -n '5,9p' "$0"; exit 0 ;;
        *) presets+=("$a") ;;
    esac
done
[ ${#presets[@]} -eq 0 ] && presets=(host-debug)

jobs=${CLIO_JOBS:-$(nproc 2>/dev/null || echo 4)}
failed=()
for p in "${presets[@]}"; do
    echo "=== $p"
    if ! cmake --preset "$p" >/dev/null || ! cmake --build --preset "$p" -j "$jobs"; then
        failed+=("$p (build)"); continue
    fi
    if [ "$run_tests" = 1 ] && cmake --list-presets=test 2>/dev/null | grep -q "\"$p\""; then
        ctest --preset "$p" -j "$jobs" || failed+=("$p (test)")
    fi
done
if [ ${#failed[@]} -gt 0 ]; then
    printf 'FAILED: %s\n' "${failed[@]}"; exit 1
fi
echo "all presets passed: ${presets[*]}"
