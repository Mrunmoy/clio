#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
# Builds one Cortex-A9 (ARMv7-A) fault-test image: build_a9.sh <fault 1..3> <out.elf>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
fault="$1"; out="$2"
crash="$root/src/crash"
arm-none-eabi-g++ -mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -std=c++20 -Os -g -ffunction-sections \
    -fdata-sections -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -Wall \
    -Wextra -Wconversion -Wsign-conversion -Wshadow -Werror -DCLIO_QEMU_FAULT="$fault" \
    -DCLIO_QEMU_BOARD="\"vexpress-a9\"" -I"$here/common" -I"$crash/include" \
    -I"$root/src/core/include" -nostartfiles --specs=nano.specs --specs=nosys.specs \
    -Wl,--gc-sections -T "$here/armv7a/link.ld" -o "$out" \
    "$here/armv7a/startup.S" "$here/common/app.cpp" "$here/armv7a/board.cpp" \
    "$crash/record.cpp" "$crash/decode.cpp" "$crash/memory.cpp" "$crash/store.cpp" \
    "$crash/capture.cpp" "$crash/output.cpp" "$crash/armv7a.cpp" \
    "$crash/arch/armv7a_target.cpp" "$crash/arch/armv7a_entry.S" "$root/src/core/wire.cpp"
