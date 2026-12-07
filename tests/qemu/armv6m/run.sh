#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Builds the ARMv6-M logging integrity test for Cortex-M0 and runs it on QEMU "microbit"
# (nRF51, emulated). Uses the clio_armv6m_atomics interrupt-masking __atomic_* functions.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${1:-$root/build/qemu-armv6m}"
mkdir -p "$out"
cpu="-mcpu=cortex-m0 -mthumb"
# shellcheck disable=SC2086
arm-none-eabi-gcc $cpu -O2 -g -ffunction-sections -Wall -Wextra -Werror -c \
    "$root/src/core/arch/armv6m_atomics.c" -o "$out/armv6m_atomics.o"
# shellcheck disable=SC2086
arm-none-eabi-g++ $cpu -std=c++20 -O2 -g -ffunction-sections -fdata-sections -fno-exceptions \
    -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -Wall -Wextra -Werror \
    -I"$root/tests/qemu/crash/common" -I"$root/src/core/include" -I"$root/src/buffer/include" \
    -I"$root/src/log/include" -nostartfiles --specs=nano.specs --specs=nosys.specs \
    -Wl,--gc-sections -Wl,--defsym=RAM_SIZE=0x4000 -T "$here/link.ld" -o "$out/armv6m.elf" \
    "$here/startup.cpp" "$here/main.cpp" "$root/src/log/logger.cpp" "$root/src/core/core.cpp" \
    "$root/src/core/wire.cpp" "$out/armv6m_atomics.o"
# No LDREX/STREX may appear: ARMv6-M would fault on them.
if arm-none-eabi-objdump -d "$out/armv6m.elf" | grep -qE '\s(ldrex|strex)'; then
    echo "FAIL: exclusive-access instruction in ARMv6-M image"; exit 1
fi
log="$out/armv6m.log"
timeout 300 qemu-system-arm -M microbit -nographic -semihosting -serial stdio -monitor none \
    -kernel "$out/armv6m.elf" </dev/null > "$log" 2>&1 || { cat "$log"; echo "FAIL: QEMU exit status $?"; exit 1; }
cat "$log"
grep -q "ARMV6M PASS" "$log"
