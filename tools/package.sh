#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Builds Release, installs to a staging prefix, verifies find_package(clio) from a separate
# consumer project, and writes dist/clio-<version>-<platform>.tar.gz plus a SHA256SUMS file.
#   tools/package.sh [preset]   (default host-release)
set -euo pipefail
cd "$(dirname "$0")/.."
preset=${1:-host-release}
version=$(sed -n 's/^    VERSION \([0-9.]*\)$/\1/p' CMakeLists.txt | head -1)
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
(cd dist && sha256sum "${name}.tar.gz" >> SHA256SUMS && sort -u -k2 SHA256SUMS -o SHA256SUMS)
echo "dist/${name}.tar.gz"
