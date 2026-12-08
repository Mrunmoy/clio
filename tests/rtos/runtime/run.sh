#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Builds and executes real RTOS kernel runtime qualification tests for Clio:
#   1. FreeRTOS (ARM Cortex-M3 kernel on QEMU mps2-an385)
#   2. Eclipse ThreadX (Linux simulator port: ports/linux/gnu)
#   3. Zephyr RTOS (qemu_cortex_m3 / lm3s6965evb on QEMU)
#
# All builds are strictly out-of-tree under build/rtos-runtime/ (or $1).
# Read-only RTOS trees are never modified.
#
# Usage: tests/rtos/runtime/run.sh [out-dir]

set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${1:-$root/build/rtos-runtime}"
mkdir -p "$out"

fail=0

run_freertos() {
    echo "============================================================"
    echo "== [1/3] Real FreeRTOS Runtime (ARM Cortex-M3 / QEMU mps2-an385)"
    echo "============================================================"
    local fr_dir="${FREERTOS_KERNEL_DIR:-}"
    if [ -z "$fr_dir" ]; then
        for cand in \
            "/home/mrumoy/sandbox/embedded/rtos/FreeRTOS/FreeRTOS/Source" \
            "/home/mrumoy/sandbox/sitehive-sandbox/agy/sitehive-firmware-common/third_party/freertos"; do
            if [ -f "$cand/tasks.c" ] && [ -f "$cand/portable/GCC/ARM_CM3/port.c" ]; then
                fr_dir="$cand"
                break
            fi
        done
    fi
    if [ -z "$fr_dir" ] || [ ! -f "$fr_dir/tasks.c" ]; then
        echo "FAIL: FreeRTOS kernel sources not found (set FREERTOS_KERNEL_DIR)"
        fail=1
        return
    fi

    local b="$out/freertos"
    cmake -S "$here/freertos" -B "$b" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_TOOLCHAIN_FILE="$root/cmake/toolchains/arm-cortex-m3.cmake" \
        -DFREERTOS_KERNEL_DIR="$fr_dir" > "$out/freertos-configure.log"
    cmake --build "$b" --target freertos_runtime > "$out/freertos-build.log"
    timeout 30 qemu-system-arm -M mps2-an385 -nographic -semihosting -monitor none \
        -kernel "$b/freertos_runtime" -serial "file:$out/freertos-run.log" < /dev/null
    cat "$out/freertos-run.log"
    if ! grep -qF "FREERTOS RUNTIME PASS" "$out/freertos-run.log"; then
        echo "FAIL: missing FREERTOS RUNTIME PASS"
        fail=1
    fi
}

run_threadx() {
    echo "============================================================"
    echo "== [2/3] Real ThreadX Runtime (Linux simulator: ports/linux/gnu)"
    echo "============================================================"
    local tx_dir="${THREADX_DIR:-/home/mrumoy/sandbox/embedded/rtos/threadx}"
    if [ ! -f "$tx_dir/common/inc/tx_api.h" ] || [ ! -f "$tx_dir/ports/linux/gnu/inc/tx_port.h" ]; then
        echo "FAIL: ThreadX kernel sources not found at $tx_dir (set THREADX_DIR)"
        fail=1
        return
    fi

    local b="$out/threadx"
    cmake -S "$here/threadx" -B "$b" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DTHREADX_DIR="$tx_dir" > "$out/threadx-configure.log"
    cmake --build "$b" --target threadx_runtime > "$out/threadx-build.log"
    timeout 30 "$b/threadx_runtime" > "$out/threadx-run.log"
    cat "$out/threadx-run.log"
    if ! grep -qF "THREADX RUNTIME PASS" "$out/threadx-run.log"; then
        echo "FAIL: missing THREADX RUNTIME PASS"
        fail=1
    fi
}

run_zephyr() {
    echo "============================================================"
    echo "== [3/3] Real Zephyr Runtime (qemu_cortex_m3 / QEMU lm3s6965evb)"
    echo "============================================================"
    local z_ws="${ZEPHYR_WORKSPACE:-/home/mrumoy/sandbox/embedded/stm32f407-zephyr}"
    if [ ! -d "$z_ws/zephyr" ] || [ ! -x "$z_ws/.venv/bin/west" ]; then
        echo "FAIL: Zephyr west workspace not found at $z_ws (set ZEPHYR_WORKSPACE)"
        fail=1
        return
    fi

    local gnuarm="${GNUARMEMB_TOOLCHAIN_PATH:-}"
    if [ -z "$gnuarm" ]; then
        for cand in /opt/st/stm32cubeide_*/plugins/*gnu-tools-for-stm32*/tools; do
            if [ -x "$cand/bin/arm-none-eabi-gcc" ]; then
                gnuarm="$cand"
                break
            fi
        done
    fi
    if [ -z "$gnuarm" ]; then
        gnuarm="$(dirname "$(dirname "$(which arm-none-eabi-gcc)")")"
    fi

    local b="$out/zephyr"
    (
        export ZEPHYR_BASE="$z_ws/zephyr"
        export ZEPHYR_TOOLCHAIN_VARIANT=gnuarmemb
        export GNUARMEMB_TOOLCHAIN_PATH="$gnuarm"
        export PATH="$z_ws/.venv/bin:$PATH"
        west build -p auto -b qemu_cortex_m3 "$here/zephyr" -d "$b" > "$out/zephyr-build.log" 2>&1
    )
    timeout 30 qemu-system-arm -cpu cortex-m3 -machine lm3s6965evb -nographic -semihosting -monitor none \
        -kernel "$b/zephyr/zephyr.elf" -serial "file:$out/zephyr-run-raw.log" < /dev/null
    tr -d '\r' < "$out/zephyr-run-raw.log" > "$out/zephyr-run.log"
    cat "$out/zephyr-run.log"
    if ! grep -qF "ZEPHYR RUNTIME PASS" "$out/zephyr-run.log"; then
        echo "FAIL: missing ZEPHYR RUNTIME PASS"
        fail=1
    fi
}

run_freertos
run_threadx
run_zephyr

echo "============================================================"
if [ "$fail" -eq 0 ]; then
    echo "ALL REAL RTOS RUNTIME TESTS PASSED (FreeRTOS + ThreadX + Zephyr)"
else
    echo "ONE OR MORE REAL RTOS RUNTIME TESTS FAILED"
fi
exit "$fail"
