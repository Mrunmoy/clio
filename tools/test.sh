#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Fast developer loop: host-debug C++ tests plus the host-tool Python tests.
set -euo pipefail
cd "$(dirname "$0")/.."
tools/build.sh host-debug
if python3 -c "import pytest" 2>/dev/null; then
    (cd host && python3 -m pytest -q tests)
else
    echo "pytest not installed: skipping host-tool tests (pip install -e 'host[test]')"
fi
