#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Canonical build, test, format, emulation, and verification runner for Clio.

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "${ROOT_DIR}"

ORIG_ARGS=("$@")
JOBS="${CLIO_JOBS:-$(nproc 2>/dev/null || echo 4)}"

usage() {
    cat <<'EOF'
Usage: ./tools/build.sh [command] [args...]

Commands:
  all (default)   Run debug, sanitizers, release, and arm builds
  debug           Configure, build, and test host-debug preset
  sanitizers      Configure, build, and test host-sanitizers preset (ASan + UBSan)
  release         Build and test host-release preset, verify no-alloc, report footprint
  arm             Cross-compile ARM Cortex-M0+/M3/M4/M7/A9 + Cortex-M4 no-alloc & footprint
  arm64           Cross-compile Linux aarch64 and test under qemu-aarch64
  clang           Configure, build, and test host-clang preset
  tsan            Verify zero TSan suppressions, then build and test host-tsan preset
  fuzz            Build and run libFuzzer smoke tests (host-fuzz preset)
  examples        Build and run example tests (ctest -L examples) + installed consumer if present
  format          Verify clang-format and static hygiene (no relative includes)
  format-fix      Format all C/C++ sources in place with clang-format
  clean           Remove build/ and dist/ directories
  emulate         Run QEMU ARM system emulation tests (and RTOS runtime tests when kernels exist)
  consume         Install to a temp prefix and verify independent find_package(clio) consumer
  benchmark       Run host micro-benchmarks (delegates to tools/benchmark.sh)
  soak            Run integrity soak workloads (delegates to tools/soak.sh)
  validate        Full local validation (format, debug, sanitizers, tsan, clang, release, arm,
                  examples, consume, and host Python pytest)
  help, -h, --help
                  Show this help message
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
            echo "[build] Missing tool(s) (${missing[*]}) on PATH; re-entering via nix develop..."
            exec "${nix_bin}" --extra-experimental-features "nix-command flakes" \
                develop "${ROOT_DIR}" --command env CLIO_IN_NIX=1 "$0" "${ORIG_ARGS[@]}"
        fi
    fi
    echo "Error: required tool(s) not found on PATH: ${missing[*]}" >&2
    exit 1
}

collect_cpp_files() {
    if git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        git ls-files '*.cpp' '*.hpp' '*.h' '*.c'
    else
        local dirs=()
        local d
        for d in src examples fuzz bench tests tools; do
            [[ -d "${d}" ]] && dirs+=("${d}")
        done
        if [[ "${#dirs[@]}" -gt 0 ]]; then
            find "${dirs[@]}" -type f \( -name '*.cpp' -o -name '*.hpp' -o -name '*.h' -o -name '*.c' \) | sort
        fi
    fi
}

verify_zero_tsan_suppressions() {
    if [[ -f tests/tsan.supp ]]; then
        local active
        active="$(grep -Ev '^[[:space:]]*(#|$)' tests/tsan.supp || true)"
        if [[ -n "${active}" ]]; then
            echo "Error: active TSan suppression(s) found in tests/tsan.supp (zero suppressions policy):" >&2
            printf '%s\n' "${active}" >&2
            exit 1
        fi
    fi
}

cmd_format() {
    echo "=== [build] Checking clang-format and static hygiene ==="
    ensure_tools clang-format
    local files
    mapfile -t files < <(collect_cpp_files)
    if [[ "${#files[@]}" -gt 0 ]]; then
        clang-format --dry-run --Werror "${files[@]}"
    fi

    local dirs=()
    local d
    for d in src examples fuzz bench tools; do
        [[ -d "${d}" ]] && dirs+=("${d}/")
    done
    if [[ "${#dirs[@]}" -gt 0 ]] && grep -rn '#include.*\.\.' "${dirs[@]}"; then
        echo "Error: relative #include detected." >&2
        exit 1
    fi
    echo "[build] Formatting and static hygiene passed."
}

cmd_format_fix() {
    echo "=== [build] Formatting C/C++ sources in place ==="
    ensure_tools clang-format
    local files
    mapfile -t files < <(collect_cpp_files)
    if [[ "${#files[@]}" -gt 0 ]]; then
        clang-format -i "${files[@]}"
    fi
    echo "[build] Formatting complete."
}

cmd_debug() {
    echo "=== [build] host-debug ==="
    ensure_tools cmake ninja ctest
    cmake --preset host-debug
    cmake --build --preset host-debug -j "${JOBS}"
    ctest --preset host-debug -j "${JOBS}" --output-on-failure
}

cmd_sanitizers() {
    echo "=== [build] host-sanitizers (ASan + UBSan) ==="
    ensure_tools cmake ninja ctest
    cmake --preset host-sanitizers
    cmake --build --preset host-sanitizers -j "${JOBS}"
    ctest --preset host-sanitizers -j "${JOBS}" --output-on-failure
}

cmd_clang() {
    echo "=== [build] host-clang ==="
    ensure_tools cmake ninja ctest clang clang++
    env -u CC -u CXX cmake --preset host-clang
    cmake --build --preset host-clang -j "${JOBS}"
    ctest --preset host-clang -j "${JOBS}" --output-on-failure
}

cmd_tsan() {
    echo "=== [build] host-tsan (zero suppressions) ==="
    ensure_tools cmake ninja ctest
    verify_zero_tsan_suppressions
    cmake --preset host-tsan
    cmake --build --preset host-tsan -j "${JOBS}"
    ctest --preset host-tsan -j "${JOBS}" --output-on-failure
}

cmd_fuzz() {
    echo "=== [build] host-fuzz (libFuzzer smoke) ==="
    ensure_tools cmake ninja ctest clang clang++
    env -u CC -u CXX cmake --preset host-fuzz
    cmake --build --preset host-fuzz -j "${JOBS}"
    ctest --preset host-fuzz -j "${JOBS}" --output-on-failure
}

cmd_release() {
    echo "=== [build] host-release + no-alloc + footprint ==="
    ensure_tools cmake ninja ctest python3
    cmake --preset host-release
    cmake --build --preset host-release -j "${JOBS}"
    ctest --preset host-release -j "${JOBS}" --output-on-failure
    cmake --build --preset host-release --target clio_verify_no_alloc clio_report_footprint
}

cmd_arm() {
    echo "=== [build] ARM Cortex-M0+/M3/M4/M7/A9 + Cortex-M4 no-alloc & footprint ==="
    ensure_tools cmake ninja python3 arm-none-eabi-g++ arm-none-eabi-nm arm-none-eabi-size
    local presets=(
        arm-cortex-m0plus
        arm-cortex-m3
        arm-cortex-m4
        arm-cortex-m7
        arm-cortex-a9
    )
    local p
    for p in "${presets[@]}"; do
        echo "--- [build] ${p} ---"
        env -u CC -u CXX -u AR -u NM -u SIZE -u OBJCOPY -u OBJDUMP \
            cmake --preset "${p}"
        cmake --build --preset "${p}" -j "${JOBS}"
    done
    cmake --build --preset arm-cortex-m4 --target clio_verify_no_alloc clio_report_footprint
}

cmd_arm64() {
    echo "=== [build] Linux aarch64 (qemu-aarch64) ==="
    if command -v aarch64-linux-gnu-g++ >/dev/null 2>&1; then
        ensure_tools cmake ninja ctest aarch64-linux-gnu-g++ qemu-aarch64
    elif command -v aarch64-unknown-linux-gnu-g++ >/dev/null 2>&1; then
        ensure_tools cmake ninja ctest aarch64-unknown-linux-gnu-g++ qemu-aarch64
    else
        ensure_tools cmake ninja ctest aarch64-linux-gnu-g++ qemu-aarch64
    fi
    env -u CC -u CXX -u AR -u NM -u SIZE -u OBJCOPY -u OBJDUMP \
        cmake --preset aarch64-linux
    cmake --build --preset aarch64-linux -j "${JOBS}"
    ctest --preset aarch64-linux -j "${JOBS}" --output-on-failure
}

run_installed_consumer_dir() {
    local consumer_src="$1"
    local prefix="$2"
    local consumer_build="$3"
    local label="$4"

    echo "--- [build] Verifying installed consumer: ${label} ---"
    rm -rf "${consumer_build}"
    cmake -S "${consumer_src}" -B "${consumer_build}" -G Ninja \
        -DCMAKE_PREFIX_PATH="${prefix}"
    cmake --build "${consumer_build}" -j "${JOBS}"
    if [[ -f "${consumer_build}/CTestTestfile.cmake" ]]; then
        ctest --test-dir "${consumer_build}" --output-on-failure
    elif [[ -x "${consumer_build}/consumer" ]]; then
        "${consumer_build}/consumer"
    else
        local exe
        exe="$(find "${consumer_build}" -maxdepth 2 -type f -executable \
            ! -path '*/CMakeFiles/*' ! -name '*.sh' | head -n 1 || true)"
        if [[ -z "${exe}" ]]; then
            echo "Error: no runnable consumer binary found in ${consumer_build}" >&2
            exit 1
        fi
        "${exe}"
    fi
}

cmd_consume() {
    echo "=== [build] Install to temp prefix & verify find_package(clio) consumer ==="
    ensure_tools cmake ninja
    local tmp_prefix
    tmp_prefix="$(mktemp -d "${TMPDIR:-/tmp}/clio-consume.XXXXXX")"
    trap 'rm -rf "${tmp_prefix:-}"' RETURN

    local bdir="build/consume/install-build"
    rm -rf build/consume
    cmake --preset host-release -B "${bdir}" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCLIO_BUILD_TESTS=OFF \
        -DCLIO_BUILD_EXAMPLES=OFF
    cmake --build "${bdir}" -j "${JOBS}"
    cmake --install "${bdir}" --prefix "${tmp_prefix}"

    run_installed_consumer_dir \
        "tests/package_consumer" \
        "${tmp_prefix}" \
        "build/consume/package_consumer" \
        "tests/package_consumer"

    if [[ -f examples/16_installed_consumer/CMakeLists.txt ]]; then
        run_installed_consumer_dir \
            "examples/16_installed_consumer" \
            "${tmp_prefix}" \
            "build/consume/example_16_installed_consumer" \
            "examples/16_installed_consumer"
    fi
    echo "[build] Installed consumer verification passed."
}

cmd_examples() {
    echo "=== [build] Examples ==="
    ensure_tools cmake ninja ctest
    cmake --preset host-debug -DCLIO_BUILD_EXAMPLES=ON
    cmake --build --preset host-debug -j "${JOBS}"
    if ctest --test-dir build/host-debug -L examples -N 2>/dev/null | grep -Eq 'Total Tests: [1-9]'; then
        ctest --test-dir build/host-debug -L examples -j "${JOBS}" --output-on-failure
    else
        echo "[build] Note: no CTest tests labeled 'examples' found in this tree."
    fi
    if [[ -f examples/16_installed_consumer/CMakeLists.txt ]]; then
        cmd_consume
    fi
}

has_rtos_kernels() {
    local fr_dir="${FREERTOS_KERNEL_DIR:-}"
    if [[ -z "${fr_dir}" ]]; then
        local cand
        for cand in \
            "/home/mrumoy/sandbox/embedded/rtos/FreeRTOS/FreeRTOS/Source" \
            "/home/mrumoy/sandbox/sitehive-sandbox/agy/sitehive-firmware-common/third_party/freertos"; do
            if [[ -f "${cand}/tasks.c" && -f "${cand}/portable/GCC/ARM_CM3/port.c" ]]; then
                fr_dir="${cand}"
                break
            fi
        done
    fi
    local tx_dir="${THREADX_DIR:-/home/mrumoy/sandbox/embedded/rtos/threadx}"
    local z_ws="${ZEPHYR_WORKSPACE:-/home/mrumoy/sandbox/embedded/stm32f407-zephyr}"

    [[ -n "${fr_dir}" && -f "${fr_dir}/tasks.c" ]] &&
        [[ -f "${tx_dir}/common/inc/tx_api.h" && -f "${tx_dir}/ports/linux/gnu/inc/tx_port.h" ]] &&
        [[ -d "${z_ws}/zephyr" && -x "${z_ws}/.venv/bin/west" ]]
}

cmd_emulate() {
    echo "=== [build] QEMU ARM emulation tests ==="
    ensure_tools cmake ninja arm-none-eabi-gcc qemu-system-arm python3
    env -u CC -u CXX -u AR -u NM -u SIZE -u OBJCOPY -u OBJDUMP bash tests/qemu/crash/run.sh
    env -u CC -u CXX -u AR -u NM -u SIZE -u OBJCOPY -u OBJDUMP bash tests/qemu/armv6m/run.sh
    env -u CC -u CXX -u AR -u NM -u SIZE -u OBJCOPY -u OBJDUMP bash examples/qemu_acceptance/run.sh
    if [[ -x tests/rtos/runtime/run.sh ]] && has_rtos_kernels; then
        echo "=== [build] Real RTOS runtime qualification tests ==="
        env -u CC -u CXX -u AR -u NM -u SIZE -u OBJCOPY -u OBJDUMP bash tests/rtos/runtime/run.sh
    else
        echo "[build] Note: external RTOS kernel trees not all present; skipping tests/rtos/runtime/run.sh."
    fi
}

cmd_benchmark() {
    echo "=== [build] Host micro-benchmarks ==="
    ensure_tools cmake ninja
    bash tools/benchmark.sh "$@"
}

cmd_soak() {
    echo "=== [build] Integrity soak workloads ==="
    ensure_tools cmake ninja
    bash tools/soak.sh "$@"
}

run_host_pytest() {
    echo "=== [build] Host Python tools (pytest) ==="
    if command -v pytest >/dev/null 2>&1; then
        PYTHONPATH="${ROOT_DIR}/host${PYTHONPATH:+:${PYTHONPATH}}" pytest -q host/tests
    elif python3 -m pytest --version >/dev/null 2>&1; then
        PYTHONPATH="${ROOT_DIR}/host${PYTHONPATH:+:${PYTHONPATH}}" python3 -m pytest -q host/tests
    else
        echo "Error: pytest not found (install pytest or run inside nix develop)." >&2
        exit 1
    fi
}

cmd_validate() {
    echo "=== [build] Full local validation ==="
    cmd_format
    cmd_debug
    cmd_sanitizers
    cmd_tsan
    cmd_clang
    cmd_release
    cmd_arm
    cmd_examples
    cmd_consume
    run_host_pytest
    echo "=== [build] Full local validation PASSED ==="
}

cmd_clean() {
    echo "=== [build] Cleaning build/ and dist/ ==="
    rm -rf build dist
}

CMD="${1:-all}"
if [[ $# -gt 0 ]]; then
    shift
fi

case "${CMD}" in
    all|ci)
        cmd_debug
        cmd_sanitizers
        cmd_release
        cmd_arm
        ;;
    debug)            cmd_debug ;;
    sanitizers)       cmd_sanitizers ;;
    release)          cmd_release ;;
    arm)              cmd_arm ;;
    arm64)            cmd_arm64 ;;
    clang)            cmd_clang ;;
    tsan)             cmd_tsan ;;
    fuzz)             cmd_fuzz ;;
    examples)         cmd_examples ;;
    format)           cmd_format ;;
    format-fix)       cmd_format_fix ;;
    clean)            cmd_clean ;;
    emulate)          cmd_emulate ;;
    consume)          cmd_consume ;;
    benchmark)        cmd_benchmark "$@" ;;
    soak)             cmd_soak "$@" ;;
    validate)         cmd_validate ;;
    help|-h|--help)   usage ;;
    *)
        echo "Unknown command: ${CMD}" >&2
        usage >&2
        exit 1
        ;;
esac
