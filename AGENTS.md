# Clio Engineering Guide (AGENTS.md)

This file summarizes the repository's non-negotiable engineering invariants and canonical workflows. Read [`docs/CODING_STANDARD.md`](docs/CODING_STANDARD.md) and [`CONTRIBUTING.md`](CONTRIBUTING.md) before making changes.

## Core Invariants

- **C++20, embedded-first:** All library targets under `src/` compile with `-fno-exceptions -fno-rtti` and strict warnings (`-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror`).
- **Zero dynamic allocation:** No `malloc`/`free`/`new`/`delete` or heap-allocating STL containers in `src/` libraries. Enforced by `clio_verify_no_alloc` (`tools/check_no_alloc.py`). All rings, buffers, and regions are caller-owned.
- **Zero-cost elimination:** Disabled instrumentation must evaluate zero arguments and emit identical machine code to an uninstrumented baseline (`tests/elimination`, `docs/ELIMINATION.md`).
- **Explicit error handling:** Never discard `[[nodiscard]]` or `init()` return values with `(void)` casts; propagate or handle `clio::status` explicitly.
- **Header & include hygiene:** Every source file begins with the SPDX MIT header (`// SPDX-License-Identifier: MIT` and `// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>`). Never use relative `#include ".."` directives.
- **TSan cleanliness:** Keep `tests/tsan.supp` free of suppressions.
- **Provenance & specs:** Preserve Elysium crash-capture attribution (`docs/PROVENANCE.md`, `docs/CRASH_CAPTURE.md`). Never commit restricted specifications or external reference archives.
- **No AI attribution:** Do not add AI attribution or session notes to code, docs, commits, or PRs.
- **Honest reporting:** Clearly separate physical hardware qualification (none yet), QEMU target emulation, RTOS simulation, and host micro-benchmarks.

## Canonical Commands

All required toolchains (GCC, Clang, `arm-none-eabi-gcc`, `aarch64-linux-gnu-g++`, QEMU, `clang-format`, Python) are available via `nix develop` (`flake.nix`):

```bash
./tools/build.sh                                      # host-debug build + CTest
./tools/build.sh host-sanitizers host-tsan host-clang # sanitizers + Clang
./tools/build.sh --no-test arm-cortex-m4              # Cortex-M4 cross-build
./tools/format.sh --check                             # verify clang-format (omit --check to format)
./tools/validate.sh                                   # full validation suite
./tools/release.sh next-version                       # query next patch tag (CI release helper)
```

Additional targeted suites:

```bash
(cd host && python3 -m pytest)       # Python host tools + schema/export validation
tests/qemu/crash/run.sh              # 12/12 QEMU Cortex-M3/M4/M7 + Cortex-A9 crash capture
tests/qemu/armv6m/run.sh             # QEMU Cortex-M0 interrupt-masking atomics
tests/rtos/runtime/run.sh            # FreeRTOS, ThreadX, and Zephyr runtime qualification
examples/qemu_acceptance/run.sh      # Cortex-M4 full vs release-silent acceptance
```

## Documentation Discipline

- Keep `README.md`, `docs/CAPABILITIES.md`, `docs/KNOWN_LIMITATIONS.md`, and `docs/TESTING.md` synchronized with verified test results.
- Keep commit messages short, imperative, and scoped (`feat(...)`, `fix(...)`, `docs(...)`, `test(...)`, `ci(...)`, `chore(...)`).
