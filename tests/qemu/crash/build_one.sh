#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
# Builds one firmware image: build_one.sh <family m|m0|a9> <cpu flags> <fault 1..3> <out.elf>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
family="$1"; cpu="$2"; fault="$3"; out="$4"
crash="$root/src/crash"
common_src=("$here/common/app.cpp" "$crash/record.cpp" "$crash/decode.cpp" "$crash/memory.cpp"
            "$crash/store.cpp" "$crash/capture.cpp" "$crash/output.cpp" "$root/src/core/wire.cpp")
extra=()
if [ "$family" = m ] || [ "$family" = m0 ]; then
    stub="$crash/arch/armv7m_entry.S"
    extra=(-Wl,--defsym=RAM_SIZE=0x40000)
    if [ "$family" = m0 ]; then
        stub="$crash/arch/armv6m_entry.S"
        extra=(-DCLIO_QEMU_NRF51 -Wl,--defsym=RAM_SIZE=0x4000)
    fi
    src=("$here/cortex_m/board.cpp" "$here/cortex_m/triggers.S" "$crash/cortex_m.cpp"
         "$crash/arch/cortex_m_target.cpp" "$stub")
    ld="$here/cortex_m/link.ld"
else
    src=("$here/cortex_a9/board.cpp" "$here/cortex_a9/start.S" "$crash/armv7a.cpp"
         "$crash/arch/armv7a_target.cpp" "$crash/arch/armv7a_entry.S")
    ld="$here/cortex_a9/link.ld"
fi
# shellcheck disable=SC2086
arm-none-eabi-g++ $cpu -std=c++20 -Os -g -ffunction-sections -fdata-sections -fno-exceptions \
    -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -Wall -Wextra -Wconversion \
    -Wsign-conversion -Wshadow -Werror -DCLIO_QEMU_FAULT="$fault" -I"$here/common" \
    -I"$crash/include" -I"$root/src/core/include" -nostartfiles --specs=nano.specs \
    --specs=nosys.specs -Wl,--gc-sections -T "$ld" "${extra[@]}" -o "$out" "${common_src[@]}" \
    "${src[@]}"
