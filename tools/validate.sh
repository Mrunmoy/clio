#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Full pre-merge validation, as CI runs it: every preset, host tools, QEMU emulation tests,
# fuzz smoke and the package consumer. Long campaigns are in tools/fuzz.sh and tools/soak.sh.
set -euo pipefail
cd "$(dirname "$0")/.."
tools/build.sh host-debug host-release host-clang host-sanitizers host-tsan aarch64-linux host-fuzz
tools/build.sh --no-test arm-cortex-m0plus arm-cortex-m3 arm-cortex-m4 arm-cortex-m7 arm-cortex-a9
(cd host && python3 -m pytest -q tests)
tests/qemu/crash/run.sh
tests/qemu/armv6m/run.sh
examples/qemu_acceptance/run.sh
tools/package.sh host-release
echo "validation passed"
