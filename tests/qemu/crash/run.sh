#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
# Emulated fault tests: real exception entry on QEMU mps2 Cortex-M3/M4/M7 models.
# Each image triggers one fault, clio::crash captures it, and the output is checked for the
# expected fault kind and status bits; the binary record is decoded by the host tool.
# Usage: run.sh [out-dir]. Exit status is non-zero on any failure.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${1:-$root/build/qemu-crash}"
mkdir -p "$out"
fail=0
# machine | cpu flags
targets=(
    "mps2-an385|-mcpu=cortex-m3 -mthumb"
    "mps2-an386|-mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard"
    "mps2-an500|-mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard"
)
# fault | expected text fragments (all must appear)
faults=(
    "1|Fault: UsageFault|DIVBYZERO"
    "2|Fault: BusFault|PRECISERR|BFARVALID"
    "3|Fault: UsageFault|UNDEFINSTR"
)
for t in "${targets[@]}"; do
    machine="${t%%|*}"; cpu="${t#*|}"
    for f in "${faults[@]}"; do
        IFS='|' read -r -a parts <<< "$f"
        fault="${parts[0]}"
        elf="$out/${machine}-fault${fault}.elf"
        log="$out/${machine}-fault${fault}.log"
        "$here/build_one.sh" "$machine" "$cpu" "$fault" "$elf"
        set +e
        timeout 20 qemu-system-arm -M "$machine" -nographic -semihosting -kernel "$elf" \
            -serial mon:stdio > "$log" 2>&1
        rc=$?
        set -e
        ok=1
        [ "$rc" -eq 0 ] || ok=0
        for frag in "${parts[@]:1}" "QEMU-TEST store_status=ok" "=== CRASH DUMP END ==="; do
            grep -q -- "$frag" "$log" || { ok=0; echo "  missing: $frag"; }
        done
        # Binary record: hex lines between markers, decoded independently by the host tool.
        hex="$(sed -n '/=== CRASH RECORD BEGIN/,/=== CRASH RECORD END/p' "$log" | grep -v 'CRASH RECORD' | tr -d '\r\n ')"
        if [ -n "$hex" ]; then
            python3 -c "import sys; sys.stdout.buffer.write(bytes.fromhex(sys.argv[1]))" "$hex" > "$out/${machine}-fault${fault}.bin"
            if ! PYTHONPATH="$root/host" python3 -m clio_tools.cli crash "$out/${machine}-fault${fault}.bin" --elf "$elf" \
                > "$out/${machine}-fault${fault}.decoded.txt" 2>&1; then
                ok=0; echo "  host decode failed"
            fi
            grep -q "clio_qemu_" "$out/${machine}-fault${fault}.decoded.txt" || { ok=0; echo "  PC not symbolicated"; }
        else
            ok=0; echo "  no binary record in output"
        fi
        if [ "$ok" -eq 1 ]; then
            echo "PASS $machine fault=$fault"
        else
            echo "FAIL $machine fault=$fault (rc=$rc, log $log)"; fail=1
        fi
    done
done
exit "$fail"
