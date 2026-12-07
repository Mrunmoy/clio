#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
# Builds one Cortex-M fault-test image: build_one.sh <board-name> "<cpu flags>" <fault 1..3> <out.elf>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
board="$1"; cpu="$2"; fault="$3"; out="$4"
crash="$root/src/crash"
# shellcheck disable=SC2086
arm-none-eabi-g++ $cpu -std=c++20 -Os -g -ffunction-sections -fdata-sections -fno-exceptions \
    -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -Wall -Wextra -Wconversion \
    -Wsign-conversion -Wshadow -Werror -DCLIO_QEMU_FAULT="$fault" -DCLIO_QEMU_BOARD="\"$board\"" \
    -I"$here/common" -I"$crash/include" -I"$root/src/core/include" -nostartfiles \
    --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections -Wl,--defsym=RAM_SIZE=0x40000 \
    -T "$here/cortex_m/link.ld" -o "$out" \
    "$here/common/app.cpp" "$here/cortex_m/board.cpp" "$here/cortex_m/triggers.S" \
    "$crash/record.cpp" "$crash/decode.cpp" "$crash/memory.cpp" "$crash/store.cpp" \
    "$crash/capture.cpp" "$crash/output.cpp" "$crash/cortex_m.cpp" \
    "$crash/arch/cortex_m_target.cpp" "$crash/arch/armv7m_entry.S" "$root/src/core/wire.cpp"
