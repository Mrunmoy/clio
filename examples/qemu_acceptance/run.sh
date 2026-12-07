#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
# Builds and runs the acceptance firmware on QEMU mps2-an386 (Cortex-M4F) in two configurations
# (full instrumentation, release-silent), decodes the binary capture with the host toolkit and
# checks the expected records, counters and footprint. Usage: run.sh [out-dir]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
out="${1:-$root/build/qemu-acceptance}"
mkdir -p "$out"
export PYTHONPATH="$root/host${PYTHONPATH:+:$PYTHONPATH}"
fail=0
check() { if grep -qF -- "$2" "$1"; then echo "  ok: $2"; else echo "  FAIL: missing '$2' in $1"; fail=1; fi; }
absent() { if grep -qF -- "$2" "$1"; then echo "  FAIL: unexpected '$2' in $1"; fail=1; else echo "  ok: absent '$2'"; fi; }

for cfg in full silent; do
    b="$out/build-$cfg"
    extra=()
    [ "$cfg" = silent ] && extra=(-DCLIO_PROFILE=release-silent)
    cmake -S "$here" -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel \
        -DCMAKE_TOOLCHAIN_FILE="$root/cmake/toolchains/arm-cortex-m4.cmake" "${extra[@]}" > "$out/$cfg-configure.log"
    cmake --build "$b" > "$out/$cfg-build.log"
    timeout 30 qemu-system-arm -M mps2-an386 -nographic -semihosting -monitor none \
        -kernel "$b/acceptance" -serial "file:$out/$cfg-capture.bin" -serial "file:$out/$cfg-console.txt"
    arm-none-eabi-size -A "$b/acceptance" > "$out/$cfg-size.txt"
    arm-none-eabi-strings -a "$b/acceptance" > /dev/null
done

echo "== full instrumentation"
c="$out/full-console.txt"
check "$c" "ACCEPT evaluated_phase1=2"   # DEBUG(storage) and ERROR(network) only
check "$c" "ACCEPT evaluated_total=3"    # runtime-filtered INFO not evaluated
check "$c" "ACCEPT detached"
check "$c" "ACCEPT undelivered=3"
check "$c" "ACCEPT logger_dropped=0"
check "$c" "ACCEPT end"
python3 -m clio_tools.cli dict "$out/build-full/acceptance" -o "$out/full.events.json"
python3 -m clio_tools.cli decode "$out/full-capture.bin" --dictionary "$out/full.events.json" > "$out/full-decoded.txt"
python3 -m clio_tools.cli analyse "$out/full-capture.bin" --dictionary "$out/full.events.json" > "$out/full-analyse.txt"
d="$out/full-decoded.txt"
check "$d" "INFO      stdio: Acquisition started"
check "$d" "stdio: Storage mounted"
check "$d" "INFO      storage: Network connected"
check "$d" "storage: dma_completed channel=3 bytes=4096"
check "$d" "WARNING   syslog: acq: Disk 91% full"
check "$d" "ERROR     syslog: acq: Sensor imu0 timeout"
absent "$d" "masked by setlogmask"
check "$d" "DEBUG     storage: Writing 512 bytes"
absent "$d" "Link flap"
check "$d" "ERROR     network: Link down 3"
absent "$d" "Filtered at runtime"
check "$d" "Error passes runtime filter 11"
check "$d" "storage: Transport reconnected"
check "$d" "loss sink_dropped=3"
check "$out/full-analyse.txt" "RECONCILES"
# Deferred formatting: format strings live only in the non-allocated clio_dict section.
if arm-none-eabi-objcopy -O binary "$out/build-full/acceptance" "$out/full-image.bin" &&
   grep -q "Writing {} bytes" "$out/full-image.bin"; then
    echo "  FAIL: format string present in the flash image"; fail=1
else
    echo "  ok: format strings absent from the flash image (dictionary only in ELF)"
fi

echo "== release-silent"
c="$out/silent-console.txt"
check "$c" "ACCEPT begin disabled"
check "$c" "ACCEPT evaluated_total=0"
check "$c" "Acquisition started"   # printf goes to the board console without Clio
check "$c" "ACCEPT end"
if [ -s "$out/silent-capture.bin" ]; then echo "  FAIL: capture channel used"; fail=1; else echo "  ok: no capture output"; fi
if arm-none-eabi-nm "$out/build-silent/acceptance" | grep -qi "clio"; then
    echo "  FAIL: Clio symbols linked in silent build"; arm-none-eabi-nm "$out/build-silent/acceptance" | grep -i clio | head; fail=1
else
    echo "  ok: no Clio symbols linked"
fi
if arm-none-eabi-readelf -S "$out/build-silent/acceptance" | grep -q clio_dict; then
    echo "  FAIL: dictionary present"; fail=1
else
    echo "  ok: no dictionary section"
fi

echo "== footprint (arm-none-eabi-size, bytes)"
for cfg in full silent; do
    text=$(awk '$1==".text"{t+=$2} $1==".ARM.exidx"{t+=$2} $1==".note.gnu.build-id"{t+=$2} END{print t}' "$out/$cfg-size.txt")
    data=$(awk '$1==".data"{print $2}' "$out/$cfg-size.txt")
    bss=$(awk '$1==".bss"{print $2}' "$out/$cfg-size.txt")
    dict=$(awk '$1=="clio_dict"{print $2}' "$out/$cfg-size.txt")
    echo "  $cfg: flash=$((text + data)) data=$data bss=$bss clio_dict(ELF only)=${dict:-0}"
    grep -E "malloc_calls|stack_high_water" "$out/$cfg-console.txt" | sed "s/^/  $cfg: /"
done
exit "$fail"
