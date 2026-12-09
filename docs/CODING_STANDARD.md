# Clio coding standard

Applies to every file under `src/`, `examples/`, `tests/`, and `tools/` written for
`clio`. `.clang-format` at the repository root enforces the mechanical parts; this
document is the source of truth.

## 1. Language

- **C++20** only. No C source files except where an OS, RTOS, or target architecture
  ABI explicitly requires C or assembly (for example, `src/core/arch/armv6m_atomics.c`
  and Cortex-M/A crash entry stubs). `extern "C"` only where an OS, RTOS, newlib, or
  vendor C ABI explicitly requires a C symbol.
- Library code (everything under `src/` except host-only test harnesses):
  - **No dynamic memory allocation** (`malloc`, `calloc`, `realloc`, `free`,
    allocating `new`/`delete`, `std::vector`, `std::string`, `std::list`,
    `std::map`, `std::unordered_map`, `std::shared_ptr`, `std::function`, or
    any container with hidden heap allocation). Enforced by `clio_verify_no_alloc`.
  - **No exceptions** (`-fno-exceptions`).
  - **No RTTI** (`-fno-rtti`).
  - **Caller-owned storage:** buffers, rings, staging areas, and flight-recorder
    regions are supplied by the caller; core libraries hold no hidden heap or
    unbounded static RAM.
- Prefer compile time: `constexpr`, `consteval`, `static_assert`, `if constexpr`,
  `std::span`, concepts, and templates where they clarify contracts without bloating
  flash or compile times.
- **Zero-cost compile-time elimination:** disabled instrumentation macros must
  evaluate no arguments, emit no strings or dictionary entries, and produce code
  identical to an uninstrumented build (`docs/ELIMINATION.md`).
- Avoid macros for constants or logic except where required for call-site source
  location, compile-time elimination, or module selection; use `constexpr`,
  `enum class`, and `inline` functions elsewhere.

## 2. Naming (follows the C++ standard library)

| Element | Style | Example |
|---|---|---|
| Files, folders | `snake_case` | `text_sink.hpp`, `ring.cpp` |
| Namespaces | `snake_case`, rooted at `clio` | `clio::buffer`, `clio::sinks` |
| Classes, structs, unions | `snake_case` | `mpsc_ring`, `text_sink`, `clock_source` |
| Enums and their values | `snake_case` | `enum class status { ok, no_space }` |
| Functions, methods | `snake_case` | `parse_record()`, `drain()` |
| Variables, parameters | `snake_case` | `priority_reserve`, `payload_len` |
| Private/protected members | `m_` + `snake_case` | `m_ring`, `m_writer` |
| Constants (`constexpr`, `static const`) | `k_` + `snake_case` | `k_count`, `k_max_sinks` |
| Template parameters | `PascalCase` | `template <typename T, std::size_t Capacity>` |
| Type aliases | `snake_case`, `_t` suffix not used | `using bytes_view = std::span<const std::uint8_t>;` |
| Macros (only when unavoidable) | `SCREAMING_SNAKE_CASE` | `CLIO_INFO`, `CLIO_MAX_SINKS` |
| Test files | `test_<name>.cpp` | `test_logger.cpp` |

Include units in names when not obvious: `timeout_ms`, `frequency_hz`,
`uncertainty_ns`, `max_bytes`.

## 3. Files

### 3.1 Licence header (every file)

```cpp
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
```

CMake, Python, and shell files use the same two lines with `#`. Formats with no
comment syntax (JSON such as `CMakePresets.json`) are covered by `LICENSE`.

### 3.2 Headers (`.hpp`)

- `#pragma once`.
- File-level Doxygen block: `@file` and `@brief`.
- Every declaration visible outside the file is documented with Doxygen
  (`@brief`, `@param`, `@return`, and `@note`/`@warning` for ownership,
  reentrancy, ISR, or timing rules).
- Include order, each group alphabetical and separated by a blank line:
  1. this module's own header (in its `.cpp` only),
  2. other `clio` headers (`"clio/core/types.hpp"`),
  3. external/platform headers (`<gtest/gtest.h>`, `<FreeRTOS.h>`),
  4. standard library (`<cstdint>`, `<span>`).

### 3.3 Sources (`.cpp`)

- No Doxygen repeats. The header documents *what*; `.cpp` comments explain
  non-obvious *why* (RFC section, ARM architectural rule, concurrency invariant,
  or trade-off).
- File-local constants, helpers, and statics go at the top in an anonymous
  namespace before any function definition.
- Definitions appear in the same order and under the same section markers as
  in the header.

### 3.4 Section markers (headers and sources)

```cpp
// ── construction ─────────────────────────────────────────────
// ── parsing ──────────────────────────────────────────────────
// ── file-local ───────────────────────────────────────────────
```

Lower-case title, box-drawing rule to column 64.

## 4. Formatting

- **Allman** braces for namespaces, classes, functions, and control flow.
- 4-space indent, no tabs, 100-column limit.
- One declaration per line; pointer/reference binds to the type (`std::uint8_t* buf`).
- Enforced by `.clang-format`; `./tools/format.sh --check` (`clang-format --dry-run --Werror`)
  must pass.

## 5. Class layout

1. `public:` type aliases and nested types
2. `static_assert`s
3. `static constexpr` members
4. constructors / destructor
5. deleted or defaulted copy / move
6. public methods, grouped under section markers
7. `protected:` virtual methods
8. `private:` helper methods, then data members

## 6. Correctness & Embedded Safety Rules

- **Const correctness:** non-mutating methods are `const`; read-only parameters
  are `const&` / `const*` / `std::span<const std::uint8_t>`; locals that do not
  change are `const`.
- **`[[nodiscard]]`** on every function returning `bool`, `clio::status`, or a
  value the caller must inspect.
- **Explicit error propagation:** return `clio::status` (or typed result structs).
  Let error codes propagate to the caller without silently translating them unless
  required for encapsulation. Every error return (especially `init()`, `attach()`,
  `write()`) must be checked—never silence errors with `(void)` casts. Never throw,
  never use `errno`-style globals.
- **Slim signatures & SOLID:** keep functions focused (Single Responsibility)
  with small parameter lists; group cohesive parameters into typed config structs.
- **No hidden globals:** state lives in caller-owned objects wired at the
  composition root and passed by reference (with explicit `install()` hooks only
  where macro or C-bridge entry points require them).
- **Atomics:** always specify explicit memory order (`acquire`, `release`,
  `relaxed`, `acq_rel`).
- **RAII:** every scoped trace span, critical-section guard, or resource lease
  uses an RAII guard.
- **Safe parsing:** never reinterpret raw wire, syslog, or crash bytes via packed
  C++ structs. Always bounds-check and decode explicitly using byte-order helpers.
- **`auto`:** restrict to iterators, structured bindings, and lambdas.
- **No unbounded operations:** every loop, ring reservation, sink list, and
  recovery pass has a compile-time or explicitly configured upper bound.

## 7. Tests (TDD)

- GoogleTest on host (`src/<module>/tests/`), with each module consuming its own
  CMake library target (`clio::<module>`).
- Python host tools are tested with `pytest` and `Hypothesis` under `host/tests/`.
- Toggle C++ tests via `-DCLIO_BUILD_TESTS=ON|OFF`.
- Write tests first (TDD); every bug fix lands with a regression test.
- Never use real-time sleeps in unit tests; inject mock `clio::clock_source`
  instances and advance simulated time explicitly.

## 8. CMake

- Every directory has its own `CMakeLists.txt` to build its contents.
- Modules produce library targets with `clio::<module>` aliases; dependent
  modules and tests consume them via `target_link_libraries`.
- All shared headers are exposed via `target_include_directories`
  (`#include "clio/<mod>/<header>.hpp"`); never use relative paths (`../`) in
  `#include` directives.
- Compiler warnings: `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror`.
- Library targets compile with `-fno-exceptions -fno-rtti`.

## 9. Git, PRs & Documentation

- Never push directly to `main`. Create a feature branch, open a PR, and merge
  only after review and green CI.
- Keep commit messages short, imperative, and concise (`feat(...)`, `fix(...)`,
  `docs(...)`, `test(...)`, `ci(...)`, `chore(...)`). No AI attribution anywhere
  in code, docs, commits, or PRs.
- Report verification scope honestly: always distinguish physical hardware testing
  from QEMU emulation, RTOS simulation, and host micro-benchmarks.
