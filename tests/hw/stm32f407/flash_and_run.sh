#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Flash an STM32F407 ELF exclusively onto CMSIS-DAP probe 0552 (FK407M2-ZGT6)
# and verify its UART + binary Clio wire output via host_verify.py.

set -euo pipefail

if [[ $# -lt 1 ]]; then
    echo "Usage: $0 <firmware.elf> [--timeout <sec>] [--min-bin-records <N>] [--log <path>] [--bin-dump <path>]" >&2
    exit 2
fi

ELF="$1"
shift

PROBE_SERIAL="0552"
PORT="/dev/serial/by-id/usb-Raspberry_Pi_Debugprobe_Zero__CMSIS-DAP__${PROBE_SERIAL}-if01"
OOCD="/opt/st/stm32cubeide_2.2.0/plugins/com.st.stm32cube.ide.mcu.externaltools.openocd.linux64_2.4.500.202604080855/tools/bin/openocd"
SCR="/opt/st/stm32cubeide_2.2.0/plugins/com.st.stm32cube.ide.mcu.debug.openocd_2.3.400.202606220929/resources/openocd/st_scripts"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ ! -f "$ELF" ]]; then
    echo "ERROR: Firmware ELF not found: $ELF" >&2
    exit 1
fi
if [[ ! -e "$PORT" ]]; then
    echo "ERROR: Probe ${PROBE_SERIAL} UART not found: $PORT" >&2
    exit 1
fi

echo "=== [hw] Flashing $(basename "$ELF") to STM32F407 via CMSIS-DAP ${PROBE_SERIAL} ==="
sha256sum "$ELF"

# Flash & verify while keeping target halted at the end (no reset run yet).
"$OOCD" -s "$SCR" -f interface/cmsis-dap.cfg -c "adapter serial ${PROBE_SERIAL}" \
    -c "transport select swd" -c "set CLOCK_FREQ 2; set ENABLE_LOW_POWER 1" -f target/stm32f4x.cfg \
    -c "reset_config srst_only srst_nogate connect_assert_srst" \
    -c "init; reset halt; flash write_image erase ${ELF}; verify_image ${ELF}; adapter assert srst; shutdown"

echo "=== [hw] Starting host_verify.py on ${PORT} ==="
nix --extra-experimental-features "nix-command flakes" develop --command \
    python3 "${SCRIPT_DIR}/host_verify.py" --port "$PORT" --baud 115200 "$@" &
HOST_PID=$!
sleep 1.5

echo "=== [hw] Releasing STM32F407 reset via CMSIS-DAP ${PROBE_SERIAL} ==="
"$OOCD" -s "$SCR" -f interface/cmsis-dap.cfg -c "adapter serial ${PROBE_SERIAL}" \
    -c "transport select swd" -c "set CLOCK_FREQ 2; set ENABLE_LOW_POWER 1" -f target/stm32f4x.cfg \
    -c "reset_config srst_only srst_nogate connect_assert_srst" \
    -c "init; adapter deassert srst; shutdown" >/dev/null 2>&1

wait "$HOST_PID"
