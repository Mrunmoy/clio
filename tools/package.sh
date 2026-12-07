#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Builds Release, installs to a staging prefix, verifies find_package(clio) from a separate
# consumer project, and writes dist/clio-<version>-<platform>.tar.gz plus dist/SHA256SUMS.txt.
#   tools/package.sh [preset] [version]   (default preset: host-release, version: CMakeLists.txt)
set -euo pipefail
cd "$(dirname "$0")/.."
preset=${1:-host-release}
default_version=$(sed -n 's/^    VERSION \([0-9.]*\)$/\1/p' CMakeLists.txt | head -1)
version=${2:-$default_version}
version=${version#v}
stage=build/package/$preset/stage
rm -rf "build/package/${preset:?}"
bdir=build/package/$preset/build
cmake --preset "$preset" -B "$bdir" -DCMAKE_BUILD_TYPE=Release -DCLIO_BUILD_TESTS=OFF -DCLIO_BUILD_EXAMPLES=OFF >/dev/null
cmake --build "$bdir"
cmake --install "$bdir" --prefix "$stage"

if [[ "$preset" == host-* ]]; then
    cmake -S tests/package_consumer -B "build/package/$preset/consumer" -G Ninja \
        -DCMAKE_PREFIX_PATH="$PWD/$stage" >/dev/null
    cmake --build "build/package/$preset/consumer"
    "build/package/$preset/consumer/consumer"
fi

mkdir -p dist
name="clio-${version}-${preset}"
tar -C "$stage" -czf "dist/${name}.tar.gz" --transform "s,^\.,${name}," .

if [[ "$preset" == host-* ]] && [ -f host/pyproject.toml ] && python3 -m build --version >/dev/null 2>&1; then
    python3 -m build --outdir dist host
fi

(
    cd dist
    shopt -s nullglob
    files=(*.tar.gz *.whl)
    if [ "${#files[@]}" -gt 0 ]; then
        sha256sum "${files[@]}" | sort -k2 > SHA256SUMS.txt
    fi
)
echo "dist/${name}.tar.gz"
