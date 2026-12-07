#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Builds the bare-metal crash-capture firmware with arm-none-eabi-gcc, runs each image under QEMU
# with a timeout and checks the captured fault (check.py). Exits non-zero if any case fails.
#
#   tests/qemu/crash/run.sh [filter]        e.g. run.sh an500
#   OUT=<dir> QEMU_TIMEOUT=<s> tests/qemu/crash/run.sh
#
# This is emulated exception entry on QEMU models, not hardware validation.

set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${OUT:-$root/build/qemu-crash}"
tmo="${QEMU_TIMEOUT:-20}"
filter="${1:-}"
mkdir -p "$out"

for tool in arm-none-eabi-g++ qemu-system-arm python3; do
    command -v "$tool" >/dev/null || { echo "missing $tool"; exit 2; }
done

M3="-mcpu=cortex-m3 -mthumb"
M4="-mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard"
M7="-mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard"
M0="-mcpu=cortex-m0 -mthumb"
A9="-mcpu=cortex-a9 -marm -mfloat-abi=soft"

# CFSR bits: DIVBYZERO 0x02000000, PRECISERR|BFARVALID 0x8200, UNDEFINSTR 0x10000.
# flags: frame_valid 0x01, fpu_frame 0x02, sp_in_bounds 0x10.
# name | machine | family | cpu | fault | check.py arguments
cases=(
  "an385-div0|mps2-an385|m|$M3|1|--arch 2 --kind 4 --fault-name UsageFault --flags 0x11 --status 1:0x02000000 --no-addr"
  "an385-mem|mps2-an385|m|$M3|2|--arch 2 --kind 3 --fault-name BusFault --flags 0x11 --status 1:0x8200 --addr 0xCCCCCCCC:2 --retained"
  "an385-undef|mps2-an385|m|$M3|3|--arch 2 --kind 4 --fault-name UsageFault --flags 0x11 --status 1:0x10000 --no-addr --resumed"
  "an386-div0|mps2-an386|m|$M4|1|--arch 3 --kind 4 --fault-name UsageFault --flags 0x11 --status 1:0x02000000 --no-addr"
  "an386-mem|mps2-an386|m|$M4|2|--arch 3 --kind 3 --fault-name BusFault --flags 0x11 --status 1:0x8200 --addr 0xCCCCCCCC:2 --retained"
  "an386-undef|mps2-an386|m|$M4|3|--arch 3 --kind 4 --fault-name UsageFault --flags 0x13 --status 1:0x10000 --no-addr --resumed"
  "an500-div0|mps2-an500|m|$M7|1|--arch 3 --kind 4 --fault-name UsageFault --flags 0x11 --status 1:0x02000000 --status 7:0 --no-addr"
  "an500-mem|mps2-an500|m|$M7|2|--arch 3 --kind 3 --fault-name BusFault --flags 0x11 --status 1:0x8200 --addr 0xCCCCCCCC:2 --retained"
  "an500-undef|mps2-an500|m|$M7|3|--arch 3 --kind 4 --fault-name UsageFault --flags 0x13 --status 1:0x10000 --no-addr --resumed"
  "microbit-mem|microbit|m0|$M0|2|--arch 1 --kind 1 --fault-name HardFault --flags 0x11 --no-addr --retained"
  "microbit-undef|microbit|m0|$M0|3|--arch 1 --kind 1 --fault-name HardFault --flags 0x11 --no-addr --resumed"
  "a9-div0|vexpress-a9|a9|$A9|1|--arch 4 --kind 7 --fault-name UndefinedInstruction --flags 0x11 --no-addr"
  "a9-mem|vexpress-a9|a9|$A9|2|--arch 4 --kind 5 --fault-name DataAbort --flags 0x11 --status 1:0x805 --addr 0xCCCCCCCC:3"
  "a9-undef|vexpress-a9|a9|$A9|3|--arch 4 --kind 7 --fault-name UndefinedInstruction --flags 0x11 --no-addr --resumed"
)

pass=0
fail=0
for c in "${cases[@]}"; do
    IFS='|' read -r name machine family cpu fault args <<<"$c"
    [[ -n "$filter" && "$name" != *"$filter"* ]] && continue
    elf="$out/$name.elf"
    log="$out/$name.log"
    if ! "$here/build_one.sh" "$family" "$cpu" "$fault" "$elf" >"$out/$name.build.log" 2>&1; then
        echo "FAIL $name (build, see $out/$name.build.log)"
        fail=$((fail + 1))
        continue
    fi
    mach="$machine"
    extra=()
    if [ "$family" = a9 ]; then
        mach="$machine,audiodev=snd0"
        extra=(-audiodev none,id=snd0)
    fi
    timeout "$tmo" qemu-system-arm -M "$mach" "${extra[@]}" -nographic -monitor none \
        -serial stdio -semihosting-config enable=on,target=native -kernel "$elf" \
        </dev/null >"$log" 2>"$out/$name.qemu.log"
    rc=$?
    # shellcheck disable=SC2086
    if [ "$rc" -eq 0 ] && python3 "$here/check.py" "$log" $args; then
        echo "PASS $name"
        pass=$((pass + 1))
    else
        echo "FAIL $name (qemu exit $rc, log $log)"
        fail=$((fail + 1))
    fi
done
echo "qemu crash tests: $pass passed, $fail failed"
[ "$fail" -eq 0 ] && [ "$pass" -gt 0 ]
