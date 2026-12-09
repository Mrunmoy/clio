# Contributing to Clio

## Branch & PR Workflow

- `main` is protected — branch off `main` and open a Pull Request.
- Keep commits clean, imperative, and linear (`feat(...)`, `fix(...)`, `docs(...)`, `test(...)`, `ci(...)`, `chore(...)`).
- Do not include AI attribution in code, documentation, commits, or PRs.
- Every merged PR to `main` triggers [`.github/workflows/release.yml`](.github/workflows/release.yml) once `CI` succeeds, computing the next patch tag with `./tools/release.sh next-version`.

## Hard Engineering Invariants

See [`docs/CODING_STANDARD.md`](docs/CODING_STANDARD.md) and [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for full details:

- **Zero dynamic allocation:** No `new`/`malloc` anywhere in `src/` static libraries (verified by `clio_verify_no_alloc`), `-fno-exceptions`, `-fno-rtti`, and caller-owned bounded storage.
- **Zero-cost compile-time elimination:** Disabled instrumentation macros must evaluate no arguments and emit identical object code to an uninstrumented build (`tests/elimination`).
- **Hygiene:** SPDX MIT license headers on all source files, no relative `#include ".."` paths, and no discarded `[[nodiscard]]` / `init()` return values.
- **Formatting:** Format all C/C++ changes with `clang-format` (`.clang-format`), verified via `./tools/format.sh --check`.
- **Thread safety:** ThreadSanitizer must remain clean with zero suppressions (`tests/tsan.supp`).
- **Specifications:** Only redistributable specifications belong in `specs/reference/`; restricted reference documents stay out and are fetched locally to gitignored `specs/downloads/` via `tools/fetch_specifications.py`.
- **Honest qualification:** Always distinguish physical hardware testing (none yet) from QEMU emulation, RTOS simulation, and host micro-benchmarks.

## Required Checks Before Opening a PR

```bash
./tools/build.sh                                      # host-debug: build + C++ test suite
./tools/build.sh host-sanitizers host-tsan host-clang # ASan+UBSan, TSan (0 suppressions), Clang
./tools/build.sh --no-test arm-cortex-m4              # ARM Cortex-M4 build + zero-alloc check
./tools/format.sh --check                             # clang-format verification (run without --check to fix)
```

For full local CI parity (host Python tools, QEMU crash/ARMv6-M/acceptance, RTOS runtime, and packaging):

```bash
./tools/validate.sh
```

## Licensing

Contributions are submitted under the repository's MIT License ([`LICENSE`](LICENSE)), with SPDX license headers on all source files.
