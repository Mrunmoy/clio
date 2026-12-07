# Compile-time elimination

Clio's promise is that instrumentation which is compiled out costs nothing: no code, no strings,
no dictionary entries, no symbols, no static RAM, and no evaluation of call-site arguments.
`tests/elimination/check.py` verifies that promise and runs as the `clio_elimination` CTest.

## Method

`tests/elimination/app.cpp` holds one function, `elim_work`, with the same application logic
in every variant. It carries a trace scope, a profile scope, four log statements in two modules
(storage, network) at DEBUG/ERROR/WARNING/ERROR, a structured event, and a trace instant in
the loop. Every log argument goes through `observe()`, which counts evaluations. The baseline
variant (`ELIM_BASELINE=1`) has no Clio include or macro at all.

Each variant differs only in its generated `clio_generated_config.h`:

| Variant | Configuration | Expected argument evaluations |
|---|---|---|
| baseline | no Clio | 0 |
| disabled | `CLIO_ENABLE=0`, type-checked discard (default) | 0 |
| disabled_untyped | `CLIO_ENABLE=0`, `CLIO_DISABLED_TYPECHECK=0` | 0 |
| selective_modules | storage at DEBUG with tracing; network OFF; default OFF | 2 |
| selective_levels | default level ERROR, tracing and profiling off | 2 |
| runtime_filter | everything compiled in, runtime filter at ERROR | 2 |
| full | everything compiled in | 4 |

Checks per toolchain and optimisation level (GCC and Clang at -O0/-O2 on the host, and
arm-none-eabi-g++ for Cortex-M4 at -O0/-Os):

- The `elim_work` disassembly of both disabled variants is identical to the baseline
  (addresses normalised).
- Disabled variants have no `clio_dict` section and no undefined references to any Clio symbol.
- Strings belonging to disabled modules, levels or features are absent from the object;
  strings of enabled ones are present.
- On the host, the binaries run and the count of evaluated arguments matches the table, which
  also shows that a runtime-filtered statement does not evaluate its arguments.

## Finding fixed by this test

`CLIO_PP_DISCARD_CHECKED` used `sizeof(discard_args(args...))` with `const A&` parameters.
Although the operand is unevaluated, GCC at -O0 marks a local bound to a reference as
address-taken, so the disabled build got different stack slots and a stack-protector canary.
`discard_args` now takes its parameters by value. As a consequence, an argument of a
non-copyable type does not compile in a disabled, type-checked build; Clio's argument types
(scalars, strings, byte views) are all copyable.

## Results (object file of app.cpp, bytes)

`text` and `rodata` are summed over the object's sections. `clio_dict` is placed as a
non-allocated INFO section on targets (cmake/clio_dict.ld), so it costs no target memory.
`insns` counts instructions in `elim_work` only (the Clio-enabled variants also inline
emit paths into it).

| Toolchain | Opt | Variant | text | rodata | clio_dict | insns | evaluations |
|---|---|---|---|---|---|---|---|
| gcc | -O0 | baseline | 95 | 0 | 0 | 22 | 0 |
| gcc | -O0 | disabled | 95 | 0 | 0 | 22 | 0 |
| gcc | -O0 | disabled_untyped | 95 | 0 | 0 | 22 | 0 |
| gcc | -O0 | selective_modules | 7243 | 32 | 251 | 81 | 2 |
| gcc | -O0 | selective_levels | 6159 | 16 | 125 | 58 | 2 |
| gcc | -O0 | runtime_filter | 7864 | 90 | 667 | 130 | 2 |
| gcc | -O0 | full | 7864 | 90 | 667 | 130 | 4 |
| gcc | -O2 | baseline | 37 | 0 | 0 | 17 | 0 |
| gcc | -O2 | disabled | 37 | 0 | 0 | 17 | 0 |
| gcc | -O2 | disabled_untyped | 37 | 0 | 0 | 17 | 0 |
| gcc | -O2 | selective_modules | 2697 | 16 | 253 | 162 | 2 |
| gcc | -O2 | selective_levels | 1546 | 16 | 125 | 85 | 2 |
| gcc | -O2 | runtime_filter | 4442 | 50 | 655 | 724 | 2 |
| gcc | -O2 | full | 4442 | 50 | 655 | 724 | 4 |
| clang | -O0 | baseline | 65 | 0 | 0 | 19 | 0 |
| clang | -O0 | disabled | 65 | 0 | 0 | 19 | 0 |
| clang | -O0 | disabled_untyped | 65 | 0 | 0 | 19 | 0 |
| clang | -O0 | selective_modules | 14270 | 132 | 244 | 70 | 2 |
| clang | -O0 | selective_levels | 13236 | 116 | 122 | 48 | 2 |
| clang | -O0 | runtime_filter | 14937 | 190 | 634 | 119 | 2 |
| clang | -O0 | full | 14937 | 190 | 634 | 119 | 4 |
| clang | -O2 | baseline | 30 | 0 | 0 | 12 | 0 |
| clang | -O2 | disabled | 30 | 0 | 0 | 12 | 0 |
| clang | -O2 | disabled_untyped | 30 | 0 | 0 | 12 | 0 |
| clang | -O2 | selective_modules | 2652 | 32 | 244 | 154 | 2 |
| clang | -O2 | selective_levels | 1674 | 16 | 122 | 66 | 2 |
| clang | -O2 | runtime_filter | 2997 | 82 | 634 | 260 | 2 |
| clang | -O2 | full | 2997 | 82 | 634 | 260 | 4 |
| arm-m4 | -O0 | baseline | 98 | 0 | 0 | 30 | n/a |
| arm-m4 | -O0 | disabled | 98 | 0 | 0 | 30 | n/a |
| arm-m4 | -O0 | disabled_untyped | 98 | 0 | 0 | 30 | n/a |
| arm-m4 | -O0 | selective_modules | 5992 | 32 | 251 | 80 | n/a |
| arm-m4 | -O0 | selective_levels | 4476 | 16 | 125 | 58 | n/a |
| arm-m4 | -O0 | runtime_filter | 6454 | 90 | 647 | 127 | n/a |
| arm-m4 | -O0 | full | 6454 | 90 | 647 | 127 | n/a |
| arm-m4 | -Os | baseline | 24 | 0 | 0 | 11 | n/a |
| arm-m4 | -Os | disabled | 24 | 0 | 0 | 11 | n/a |
| arm-m4 | -Os | disabled_untyped | 24 | 0 | 0 | 11 | n/a |
| arm-m4 | -Os | selective_modules | 1716 | 32 | 244 | 77 | n/a |
| arm-m4 | -Os | selective_levels | 1018 | 16 | 122 | 37 | n/a |
| arm-m4 | -Os | runtime_filter | 1900 | 74 | 634 | 206 | n/a |
| arm-m4 | -Os | full | 1900 | 74 | 634 | 206 | n/a |

The static RAM of the object (`.data` + `.bss`) is 4 bytes, the side-effect counter, in every
variant. The whole-firmware comparison of a full and a release-silent build is in
`examples/qemu_acceptance` (run.sh prints flash, data, bss, dictionary and stack figures).

Reproduce: `python3 tests/elimination/check.py --json build/elimination.json`.
