#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Canonical release script for Clio:
#   - Build & package release archives + Python wheel/sdist + footprint reports + SHA256SUMS.txt
#   - Verify local release readiness without pushing or tagging
#   - Preview next auto-incremented stable SemVer tag and inspect GitHub Releases
#   - Trigger the GitHub Actions Release workflow via workflow_dispatch

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "${ROOT_DIR}"

ORIG_ARGS=("$@")
JOBS="${CLIO_JOBS:-$(nproc 2>/dev/null || echo 4)}"

usage() {
    cat <<'EOF'
Usage: ./tools/release.sh <command> [options]

Commands:
  package [VERSION] [--require-aarch64]
      Build and package release artifacts into dist/ with SHA256SUMS.txt:
      - Linux x86_64 archive (Release, verified no-alloc, find_package consumer verified)
      - ARM Cortex-M4 archive (MinSizeRel, verified no-alloc)
      - Linux aarch64 archive (when aarch64-linux-gnu-g++ is available, or required with --require-aarch64)
      - Host Python tools wheel & sdist (when python3 -m build is available)
      - Static footprint reports (x86_64 and ARM Cortex-M4)

  next-version
      Print the next auto-bumped stable SemVer tag based on existing git tags
      (filters to stable ^v[0-9]+\.[0-9]+\.[0-9]+$ tags only).

  list
      List published GitHub Releases via gh release list.

  check [VERSION]
      Verify local release readiness without pushing or tagging:
      clean git tree, current branch, SemVer tag availability, zero TSan
      suppressions, push-safeguard status, and local toolchain availability.

  trigger [VERSION] [--prerelease] [--no-watch]
      Trigger the GitHub Actions Release workflow on main (auto-bumps patch if VERSION omitted).

  help, -h, --help
      Show this help message.

Examples:
  ./tools/release.sh next-version
  ./tools/release.sh check v0.1.0
  ./tools/release.sh package v0.1.0
  ./tools/release.sh trigger                  # Auto-bump patch version on GitHub Actions
  ./tools/release.sh trigger v0.2.0-rc.1 --prerelease
EOF
}

find_nix() {
    if command -v nix >/dev/null 2>&1; then
        command -v nix
    elif [[ -x /nix/var/nix/profiles/default/bin/nix ]]; then
        echo "/nix/var/nix/profiles/default/bin/nix"
    elif [[ -x "${HOME}/.nix-profile/bin/nix" ]]; then
        echo "${HOME}/.nix-profile/bin/nix"
    fi
}

ensure_tools() {
    local missing=()
    local tool
    for tool in "$@"; do
        if ! command -v "${tool}" >/dev/null 2>&1; then
            missing+=("${tool}")
        fi
    done
    if [[ "${#missing[@]}" -eq 0 ]]; then
        return 0
    fi
    if [[ "${CLIO_IN_NIX:-0}" != "1" ]]; then
        local nix_bin
        nix_bin="$(find_nix || true)"
        if [[ -n "${nix_bin}" ]]; then
            echo "[release] Missing tool(s) (${missing[*]}) on PATH; re-entering via nix develop..."
            exec "${nix_bin}" --extra-experimental-features "nix-command flakes" \
                develop "${ROOT_DIR}" --command env CLIO_IN_NIX=1 "$0" "${ORIG_ARGS[@]}"
        fi
    fi
    echo "Error: required tool(s) not found on PATH: ${missing[*]}" >&2
    exit 1
}

project_version() {
    local ver
    ver="$(sed -n 's/^[[:space:]]*VERSION[[:space:]]\+\([0-9][0-9.]*\)$/\1/p' CMakeLists.txt | head -n 1 || true)"
    echo "${ver:-0.1.0}"
}

python_version() {
    local ver
    ver="$(sed -n 's/^__version__[[:space:]]*=[[:space:]]*"\([^"]*\)"$/\1/p' host/clio_tools/__init__.py | head -n 1 || true)"
    echo "${ver}"
}

tag_core_version() {
    local tag="$1"
    local no_v="${tag#v}"
    echo "${no_v%%[-+]*}"
}

resolve_next_version() {
    local latest
    # Filter to stable vX.Y.Z tags only so prereleases (e.g. v0.2.0-rc.1) never cause a skip.
    latest="$(git tag --list 'v*' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V | tail -n 1 || true)"
    if [[ -z "${latest}" ]]; then
        echo "v$(project_version)"
        return
    fi
    local base="${latest#v}"
    local major minor patch
    IFS='.' read -r major minor patch <<< "${base}"
    echo "v${major}.${minor}.$((patch + 1))"
}

normalize_tag() {
    local raw="$1"
    [[ "${raw}" == v* ]] || raw="v${raw}"
    if ! [[ "${raw}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+([-.][0-9A-Za-z.]+)?$ ]]; then
        echo "Error: invalid SemVer tag '${raw}' (expected e.g. v0.1.0 or v1.0.0-rc.1)" >&2
        exit 1
    fi
    echo "${raw}"
}

cmd_list() {
    if ! command -v gh >/dev/null 2>&1; then
        echo "Error: GitHub CLI (gh) is required to list releases." >&2
        exit 1
    fi
    gh release list "$@"
}

cmd_check() {
    local tag=""
    while [[ $# -gt 0 ]]; do
        case "$1" in
            -h|--help) usage; exit 0 ;;
            -*)
                echo "Unknown option: $1" >&2
                exit 1
                ;;
            *)
                if [[ -n "${tag}" ]]; then
                    echo "Unexpected extra argument: $1" >&2
                    exit 1
                fi
                tag="$(normalize_tag "$1")"
                ;;
        esac
        shift
    done

    if [[ -z "${tag}" ]]; then
        tag="$(resolve_next_version)"
    fi

    echo "=== [release] Checking local release readiness for ${tag} ==="
    local failures=0

    # 1. Clean git working tree
    local status
    status="$(git status --porcelain)"
    if [[ -z "${status}" ]]; then
        echo "[PASS] Git working tree is clean"
    else
        echo "[FAIL] Git working tree has uncommitted changes:"
        printf '%s\n' "${status}"
        failures=$((failures + 1))
    fi

    # 2. Current branch
    local branch
    branch="$(git rev-parse --abbrev-ref HEAD)"
    if [[ "${branch}" == "main" ]]; then
        echo "[PASS] Current branch is 'main'"
    else
        echo "[WARN] Current branch is '${branch}' (GitHub Releases publish from 'main')"
    fi

    # 3. SemVer tag availability (local) & source version alignment
    if git rev-parse -q --verify "refs/tags/${tag}" >/dev/null; then
        echo "[FAIL] Tag '${tag}' already exists locally"
        failures=$((failures + 1))
    else
        echo "[PASS] SemVer tag '${tag}' is valid and available locally"
    fi

    local core_ver cmake_ver py_ver
    core_ver="$(tag_core_version "${tag}")"
    cmake_ver="$(project_version)"
    py_ver="$(python_version)"
    if [[ "${cmake_ver}" == "${core_ver}" && "${py_ver}" == "${core_ver}" ]]; then
        echo "[PASS] Source versions match ${tag} (CMake=${cmake_ver}, Python=${py_ver})"
    else
        echo "[FAIL] Version mismatch for ${tag}: expected ${core_ver}, got CMake=${cmake_ver}, Python=${py_ver}"
        failures=$((failures + 1))
    fi

    # 4. Zero TSan suppressions
    if [[ -f tests/tsan.supp ]]; then
        local active_supp
        active_supp="$(grep -Ev '^[[:space:]]*(#|$)' tests/tsan.supp || true)"
        if [[ -z "${active_supp}" ]]; then
            echo "[PASS] Zero active TSan suppressions in tests/tsan.supp"
        else
            echo "[FAIL] Active TSan suppressions found in tests/tsan.supp"
            failures=$((failures + 1))
        fi
    else
        echo "[PASS] No tests/tsan.supp file (zero TSan suppressions)"
    fi

    # 5. Push-safeguard status
    local push_url
    push_url="$(git remote get-url --push origin 2>/dev/null || echo "<no origin>")"
    if [[ "${push_url}" == "no_push" ]]; then
        echo "[INFO] Push safeguard active: origin push URL is 'no_push'"
    else
        echo "[INFO] Push safeguard: origin push URL is '${push_url}'"
    fi

    # 6. Local toolchain readiness
    local present=()
    local missing=()
    local tool
    for tool in cmake ninja python3 arm-none-eabi-g++ aarch64-linux-gnu-g++ gh; do
        if command -v "${tool}" >/dev/null 2>&1; then
            present+=("${tool}")
        else
            missing+=("${tool}")
        fi
    done
    local nix_bin
    nix_bin="$(find_nix || true)"
    echo "[INFO] Local tools on PATH: ${present[*]:-none}"
    if [[ "${#missing[@]}" -gt 0 ]]; then
        echo "[INFO] Missing on PATH: ${missing[*]} (nix fallback: ${nix_bin:-unavailable})"
    fi
    if ! command -v cmake >/dev/null 2>&1 && [[ -z "${nix_bin}" ]]; then
        echo "[FAIL] Neither cmake nor nix is available for local packaging"
        failures=$((failures + 1))
    else
        echo "[PASS] Local build/packaging environment is available"
    fi

    if [[ "${failures}" -gt 0 ]]; then
        echo "=== [release] Readiness check FAILED (${failures} issue(s)) ===" >&2
        exit 1
    fi
    echo "=== [release] Readiness check PASSED for ${tag} ==="
}

cmd_trigger() {
    if ! command -v gh >/dev/null 2>&1; then
        echo "Error: GitHub CLI (gh) is required to trigger releases." >&2
        exit 1
    fi

    local version=""
    local prerelease="false"
    local watch="true"

    while [[ $# -gt 0 ]]; do
        case "$1" in
            --prerelease) prerelease="true" ;;
            --no-watch)   watch="false" ;;
            -h|--help)    usage; exit 0 ;;
            -*)
                echo "Unknown option: $1" >&2
                exit 1
                ;;
            *)
                if [[ -n "${version}" ]]; then
                    echo "Unexpected extra argument: $1" >&2
                    exit 1
                fi
                version="$(normalize_tag "$1")"
                ;;
        esac
        shift
    done

    local dispatch_ts
    dispatch_ts="$(date -u +%Y-%m-%dT%H:%M:%SZ)"

    local gh_args=(workflow run release.yml --ref main -f "prerelease=${prerelease}")
    if [[ -n "${version}" ]]; then
        gh_args+=(-f "version=${version}")
        echo "[release] Triggering GitHub Release workflow for ${version} (prerelease=${prerelease})..."
    else
        echo "[release] Triggering GitHub Release workflow with auto-bumped version (prerelease=${prerelease})..."
    fi

    gh "${gh_args[@]}"

    if [[ "${watch}" == "true" ]]; then
        local run_id=""
        for _ in $(seq 1 15); do
            sleep 2
            run_id="$(gh run list --workflow release.yml --event workflow_dispatch --limit 5 \
                --json databaseId,createdAt \
                -q "[.[] | select(.createdAt >= \"${dispatch_ts}\")][0].databaseId // empty")"
            if [[ -n "${run_id}" ]]; then
                break
            fi
        done
        if [[ -z "${run_id}" ]]; then
            echo "Error: timed out waiting for dispatched release.yml workflow run to appear." >&2
            exit 1
        fi
        echo "[release] Watching workflow run ${run_id}..."
        gh run watch "${run_id}" --exit-status
        echo "[release] Latest releases:"
        gh release list --limit 3
    fi
}

cmd_package() {
    local tag=""
    local require_aarch64="false"

    while [[ $# -gt 0 ]]; do
        case "$1" in
            --require-aarch64) require_aarch64="true" ;;
            -h|--help)         usage; exit 0 ;;
            -*)
                echo "Unknown option: $1" >&2
                exit 1
                ;;
            *)
                if [[ -n "${tag}" ]]; then
                    echo "Unexpected extra argument: $1" >&2
                    exit 1
                fi
                tag="$(normalize_tag "$1")"
                ;;
        esac
        shift
    done

    if [[ -z "${tag}" ]]; then
        tag="$(resolve_next_version)"
    fi

    local core_ver cmake_ver py_ver
    core_ver="$(tag_core_version "${tag}")"
    cmake_ver="$(project_version)"
    py_ver="$(python_version)"
    if [[ "${cmake_ver}" != "${core_ver}" || "${py_ver}" != "${core_ver}" ]]; then
        echo "Error: release tag ${tag} (core ${core_ver}) does not match source versions (CMake=${cmake_ver}, Python=${py_ver})." >&2
        echo "Update CMakeLists.txt and host/clio_tools/__init__.py before packaging ${tag}." >&2
        exit 1
    fi

    local req_tools=(cmake ninja python3 arm-none-eabi-g++ arm-none-eabi-nm arm-none-eabi-size)
    if [[ "${require_aarch64}" == "true" ]]; then
        if command -v aarch64-unknown-linux-gnu-g++ >/dev/null 2>&1; then
            req_tools+=(aarch64-unknown-linux-gnu-g++)
        else
            req_tools+=(aarch64-linux-gnu-g++)
        fi
    fi
    ensure_tools "${req_tools[@]}"

    echo "=== [release] Packaging release artifacts for ${tag} ==="
    rm -rf dist build/release-pkg
    mkdir -p dist build/release-pkg

    # 1. Linux x86_64 (Release, no tests, no-alloc verified, find_package consumer verified)
    local x86_build="build/release-pkg/x86_64"
    local x86_stage="build/release-pkg/stage-x86_64"
    cmake --preset host-release -B "${x86_build}" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCLIO_BUILD_TESTS=OFF \
        -DCLIO_BUILD_EXAMPLES=OFF
    cmake --build "${x86_build}" -j "${JOBS}"
    cmake --build "${x86_build}" --target clio_verify_no_alloc clio_report_footprint

    mapfile -t x86_archives < <(find "${x86_build}/src" -name 'libclio_*.a' | sort)
    python3 tools/report_footprint.py --arch x86_64 "${x86_archives[@]}" \
        > build/release-pkg/footprint-x86_64.md
    cp build/release-pkg/footprint-x86_64.md "dist/clio-${tag}-footprint-x86_64.md"

    cmake --install "${x86_build}" --prefix "${x86_stage}"
    grep -Fq "set(PACKAGE_VERSION \"${core_ver}\")" "${x86_stage}/lib/cmake/clio/clioConfigVersion.cmake"
    cmake -S tests/package_consumer -B build/release-pkg/consumer-x86_64 -G Ninja \
        -DCMAKE_PREFIX_PATH="${ROOT_DIR}/${x86_stage}"
    cmake --build build/release-pkg/consumer-x86_64 -j "${JOBS}"
    build/release-pkg/consumer-x86_64/consumer

    cp LICENSE README.md build/release-pkg/footprint-x86_64.md "${x86_stage}/"
    local pkg_x86="clio-${tag}-linux-x86_64"
    tar -C "${x86_stage}" -czf "dist/${pkg_x86}.tar.gz" --transform "s,^\.,${pkg_x86}," .

    # 2. ARM Cortex-M4 (MinSizeRel, no-alloc verified, footprint reported)
    local m4_build="build/release-pkg/arm-m4"
    local m4_stage="build/release-pkg/stage-arm-m4"
    env -u CC -u CXX -u AR -u NM -u SIZE -u OBJCOPY -u OBJDUMP \
        cmake --preset arm-cortex-m4 -B "${m4_build}"
    cmake --build "${m4_build}" -j "${JOBS}"
    cmake --build "${m4_build}" --target clio_verify_no_alloc clio_report_footprint

    mapfile -t m4_archives < <(find "${m4_build}/src" -name 'libclio_*.a' | sort)
    python3 tools/report_footprint.py --size arm-none-eabi-size --arch arm-cortex-m4 "${m4_archives[@]}" \
        > build/release-pkg/footprint-arm-cortex-m4.md
    cp build/release-pkg/footprint-arm-cortex-m4.md "dist/clio-${tag}-footprint-arm-cortex-m4.md"

    cmake --install "${m4_build}" --prefix "${m4_stage}"
    grep -Fq "set(PACKAGE_VERSION \"${core_ver}\")" "${m4_stage}/lib/cmake/clio/clioConfigVersion.cmake"
    cp LICENSE README.md build/release-pkg/footprint-arm-cortex-m4.md "${m4_stage}/"
    local pkg_m4="clio-${tag}-arm-cortex-m4"
    tar -C "${m4_stage}" -czf "dist/${pkg_m4}.tar.gz" --transform "s,^\.,${pkg_m4}," .

    # 3. Linux aarch64 (optional locally; mandatory in CI with --require-aarch64)
    if command -v aarch64-linux-gnu-g++ >/dev/null 2>&1 || command -v aarch64-unknown-linux-gnu-g++ >/dev/null 2>&1; then
        local a64_build="build/release-pkg/aarch64"
        local a64_stage="build/release-pkg/stage-aarch64"
        env -u CC -u CXX -u AR -u NM -u SIZE -u OBJCOPY -u OBJDUMP \
            cmake --preset aarch64-linux -B "${a64_build}" \
            -DCMAKE_BUILD_TYPE=Release \
            -DCLIO_BUILD_TESTS=OFF \
            -DCLIO_BUILD_EXAMPLES=OFF
        cmake --build "${a64_build}" -j "${JOBS}"
        cmake --install "${a64_build}" --prefix "${a64_stage}"
        grep -Fq "set(PACKAGE_VERSION \"${core_ver}\")" "${a64_stage}/lib/cmake/clio/clioConfigVersion.cmake"
        cp LICENSE README.md "${a64_stage}/"
        local pkg_a64="clio-${tag}-linux-aarch64"
        tar -C "${a64_stage}" -czf "dist/${pkg_a64}.tar.gz" --transform "s,^\.,${pkg_a64}," .
    elif [[ "${require_aarch64}" == "true" ]]; then
        echo "Error: aarch64 cross-compiler (aarch64-linux-gnu-g++ or aarch64-unknown-linux-gnu-g++) is required when --require-aarch64 is set." >&2
        exit 1
    else
        echo "[release] Note: aarch64 cross-compiler not found locally; skipping linux-aarch64 tarball."
    fi

    # 4. Host Python wheel & sdist
    if [[ -f host/pyproject.toml ]] && (cd host && python3 -m build --version >/dev/null 2>&1); then
        (cd host && python3 -m build --outdir "${ROOT_DIR}/dist")
        local expected_whl="dist/clio_tools-${core_ver}-py3-none-any.whl"
        local expected_sdist="dist/clio_tools-${core_ver}.tar.gz"
        if [[ ! -f "${expected_whl}" || ! -f "${expected_sdist}" ]]; then
            echo "Error: expected Python artifacts ${expected_whl} and ${expected_sdist} for ${tag}." >&2
            ls -la dist/ >&2
            exit 1
        fi
    else
        echo "[release] Note: python3 -m build not available; skipping host Python wheel/sdist."
    fi

    # 5. SHA-256 checksums
    (
        cd dist
        shopt -s nullglob
        files=(*.tar.gz *.whl *.md)
        if [[ "${#files[@]}" -gt 0 ]]; then
            sha256sum "${files[@]}" | sort -k2 > SHA256SUMS.txt
        fi
    )

    echo ""
    echo "=== [release] Packaged artifacts in dist/ ==="
    ls -lh dist/
    cat dist/SHA256SUMS.txt
}

CMD="${1:-}"
if [[ -z "${CMD}" ]]; then
    usage
    exit 0
fi
shift

case "${CMD}" in
    package)          cmd_package "$@" ;;
    next-version)     resolve_next_version ;;
    list)             cmd_list "$@" ;;
    check)            cmd_check "$@" ;;
    trigger)          cmd_trigger "$@" ;;
    help|-h|--help)   usage ;;
    *)
        echo "Unknown command: ${CMD}" >&2
        usage >&2
        exit 1
        ;;
esac
