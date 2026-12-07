#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Runs every libFuzzer target for a fixed time (needs the host-fuzz preset built).
#   tools/fuzz.sh [seconds-per-target=300] [parallel=2]
# Corpora live in build/fuzz-corpus/<target>; crashes are written to build/fuzz-artifacts/.
set -euo pipefail
cd "$(dirname "$0")/.."
secs=${1:-300}
par=${2:-2}
bin=build/host-fuzz
[ -d "$bin" ] || tools/build.sh --no-test host-fuzz
mkdir -p build/fuzz-artifacts build/fuzz-logs
targets=$(find "$bin" -maxdepth 3 -type f -perm -u+x \( -name 'clio_fuzz_*' -o -name 'clio_crash_fuzz_parse' \) | sort)
run_one() {
    t=$1; secs=$2; name=$(basename "$t")
    mkdir -p "build/fuzz-corpus/$name"
    seeds=""
    [ "$name" = clio_crash_fuzz_parse ] && [ -d fuzz/host/corpus ] && seeds=fuzz/host/corpus/crash
    "$t" -max_total_time="$secs" -print_final_stats=1 -artifact_prefix="build/fuzz-artifacts/${name}-" \
        "build/fuzz-corpus/$name" $seeds > "build/fuzz-logs/$name.log" 2>&1
    rc=$?
    execs=$(sed -n 's/^stat::number_of_executed_units: *//p' "build/fuzz-logs/$name.log")
    cov=$(grep -o 'cov: [0-9]*' "build/fuzz-logs/$name.log" | tail -1)
    echo "$name rc=$rc execs=${execs:-?} ${cov}"
    return $rc
}
export -f run_one
echo "$targets" | xargs -P "$par" -I{} bash -c 'run_one {} '"$secs"
