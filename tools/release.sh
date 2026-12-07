#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Release helpers (used by .github/workflows/release.yml; never tags or publishes by itself).
#   tools/release.sh next-version   print the next patch tag after the latest vX.Y.Z tag,
#                                   or v<project version> if there is none
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-}" in
    next-version)
        latest=$(git tag --list 'v[0-9]*.[0-9]*.[0-9]*' --sort=-v:refname | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | head -1 || true)
        if [ -z "$latest" ]; then
            echo "v$(sed -n 's/^    VERSION \([0-9.]*\)$/\1/p' CMakeLists.txt | head -1)"
        else
            IFS=. read -r maj min pat <<<"${latest#v}"
            echo "v${maj}.${min}.$((pat + 1))"
        fi
        ;;
    *) echo "usage: $0 next-version" >&2; exit 2 ;;
esac
