# Clio engineering report

Version: 0.1.0. This report summarizes the architecture, deliverables, verification evidence,
and known limitations of Clio. Historical engineering notes and findings are recorded in
`docs/ENGINEERING_JOURNAL.md`.

## 1. Summary

Clio is an embedded-first C++20 observability library providing structured and deferred binary
logging, tracing, metrics, profiling, distributed trace context, a reset-surviving flight
recorder, crash capture (Cortex-M, Cortex-A, POSIX), a power-loss-safe journal, pluggable
sinks, RFC 5424 syslog, and stdio/iostream/syslog(3) compatibility, paired with a Python host
toolkit (decode, analyse, crash symbolication, Perfetto/CTF/OTLP export).

The core uses no heap, exceptions, RTTI, or OS. Memory is caller-owned and bounded. Compiled-out
instrumentation is proven to cost nothing: generated object code is identical to uninstrumented
code on GCC, Clang, and `arm-none-eabi`.

**Qualification boundary:** All embedded target results come from QEMU emulation or RTOS
simulation. **No physical hardware has been tested yet.** Host micro-benchmarks are indicative
x86-64 measurements only, not target cycle counts.

| Measure | Result |
|---|---|
| Library code | ~19,000 lines C++/asm in 14 modules; C++ unit/integration tests; Python host toolkit |
| Host C++ tests | ~437 CTest tests (`host-debug`), all passing |
| Host Python tests | 217+ pytest tests, all passing (incl. Hypothesis, Perfetto TraceProcessor, `babeltrace2`, `opentelemetry-proto`) |
| ThreadSanitizer | All host tests passing with **0** suppressions in `tests/tsan.supp` |
| Line coverage (host) | 91.6% of `src/` (6,015 / 6,567 lines on GCC `host-coverage`) |
| Build matrix | GCC, Clang, ASan+UBSan, TSan, Linux AArch64 (`qemu-aarch64`), Cortex-M0+/M3/M4/M7/A9 (`clio_verify_no_alloc`) |
| Emulated crash capture (QEMU) | 12/12: Cortex-M3/M4/M7 (divide by zero, precise bus fault, undefined instruction) and Cortex-A9 (undefined, alignment data abort, BKPT prefetch abort), decoded and symbolicated on host |
| ARMv6-M emulation (QEMU) | Logging integrity verified on emulated Cortex-M0 (`microbit`) with SysTick interrupt producer; image verified free of `LDREX`/`STREX` |
| Cortex-M4 acceptance (QEMU) | Full vs `release-silent` end-to-end demo verified with exact loss reconciliation |
| Real RTOS runtime | FreeRTOS (QEMU Cortex-M3 `mps2-an385`), Zephyr (`qemu_cortex_m3`), Eclipse ThreadX (Linux simulator) |
| Compile-time elimination | Disabled builds identical to baseline on GCC/Clang `-O0`/`-O2` and `arm-none-eabi` `-O0`/`-Os` |
| Fuzzing | 6 libFuzzer targets x 10 min (~343M executions, no findings) + Python atheris harnesses (`fuzz/host`) |
| Soak | 1-hour run (10.9B operations, 0 integrity failures, exact loss reconciliation), 8-hour soak, and 6 realistic workload modes |

## 2. Architecture

See `docs/ARCHITECTURE.md`. Call sites encode a compact binary record (16-byte header, optional
timestamp/context/core, tagged arguments) referencing a dictionary entry that lives only in the
ELF. Records enter a lock-free, ABA-hardened MPSC ring over caller memory. A caller-driven
dispatcher parses each record once and offers it to non-blocking sinks. Every drop is counted
and reported in-band so the host can prove a capture complete or list exactly what was lost.

Configuration happens at three levels: deployment profile (`CLIO_PROFILE`), global features and
levels, and per-module levels and features (`clio_register_module`), all resolved in the
preprocessor through one generated header (`docs/CONFIGURATION.md`). The runtime filter can only
narrow what was compiled in.

## 3. Deliverables by area

| Area | Location | Notes |
|---|---|---|
| Wire format v1 (normative) | `docs/EVENT_FORMAT.md`, `src/core` | Independent C++ and Python implementations agree |
| Ring, logger, macros, filter | `src/buffer`, `src/log` | ABA-hardened MPSC ring, priority reserve, stalled-producer recovery |
| Sinks and dispatcher | `src/sinks`, `src/adapters` | Stream/memory/text/callback sinks; UDP/TCP/Unix transports; FreeRTOS/ThreadX/Zephyr adapters |
| Syslog | `src/syslog` | RFC 5424 output, strict parser, RFC 5425/5426/6587 framing; `rsyslogd` interop test |
| Compatibility | `src/compat` | `printf`/`puts` via newlib `_write`, `std::cout`/`cerr`/`clog`, `syslog(3)` incl. interposition on Linux |
| Tracing, metrics, profiling | `src/trace`, `src/metrics`, `src/profile` | Exports to Perfetto, CTF, OTLP via host tools |
| Distributed | `src/distributed` | W3C `traceparent`/`tracestate`, causal ordering |
| Flight recorder | `src/flight_recorder` | Self-describing region, survives reset, TSan-clean race-free overwrite, host-decodable |
| Crash capture | `src/crash` | Derived from Elysium's design; provenance table in `docs/CRASH_CAPTURE.md` |
| Journal | `src/journal` | Power-cut simulation and 32-bit sequence wraparound tests on NOR and block devices |
| ARMv6-M atomics | `src/core/arch` | Interrupt-masking `__atomic_*`, single core |
| Host toolkit | `host/clio_tools` | `clio dict/decode/analyse/crash/flight/journal/monitor/trace/metrics` |
| Build, presets, packaging | `CMakePresets.json`, `cmake/`, `tools/` | `find_package(clio)` consumer test; release tarballs + `SHA256SUMS`; `clio_verify_no_alloc` |
| CI | `.github/workflows` | `ci.yml` (every push/PR), `scheduled.yml` (fuzz, soak, coverage), `release.yml` (`main` only) |
| Specifications | `tools/specifications.json`, `docs/SPECIFICATIONS.md` | Redistributable specs in `specs/reference/`; restricted specs fetched locally on demand |
| Docs & standards | `README.md`, `CONTRIBUTING.md`, `AGENTS.md`, `docs/` | Coding standard, architecture, normative formats, capability matrix, limitations |

## 4. Footprint and host micro-benchmarks

### Emulated Cortex-M4 footprint (QEMU acceptance firmware)

Measured via `arm-none-eabi-size` (bytes; identical application in both builds):

| Build | Flash | `.data` | `.bss` | Dictionary (ELF only) | Stack high water |
|---|---|---|---|---|---|
| Full (logging, sinks, stdio/iostream/syslog bridges) | 296,488 | 2,352 | 12,224 | 1,024 | 1,344 |
| `release-silent` | 285,768 | 1,960 | 6,568 | 0 | 300 |

Most of the flash in both builds is newlib and libstdc++ (`iostream`). The `release-silent`
build links no Clio symbols and evaluates no instrumentation arguments.

### Host micro-benchmarks (x86-64, Release, indicative only)

Measured on x86-64 Linux (indicative host numbers only; **not** embedded target cycle counts):
`CLIO_INFO` with 3 integers ~67.5 ns, runtime-filtered statement ~0.7 ns, ring
reserve+commit+peek+pop ~23 ns, COBS+CRC framing of a 48-byte record ~205 ns (bitwise CRC-32).

## 5. Validation detail

- **Elimination** (`tests/elimination`, CTest `clio_elimination`): baseline, disabled (typed
  and untyped), selective modules, selective levels, runtime filter, and full; verifies
  text/rodata/dictionary sizes, string and symbol absence, and argument-evaluation counts.
- **Sanitizers**: ASan+UBSan and TSan across the full host C++ test suite, with **zero**
  suppressions in `tests/tsan.supp`.
- **Emulated targets (QEMU)**: `tests/qemu/crash/run.sh` (12 cases across Cortex-M3/M4/M7 and
  Cortex-A9), `tests/qemu/armv6m/run.sh` (Cortex-M0 interrupt concurrency), and
  `examples/qemu_acceptance/run.sh` (Cortex-M4 full vs `release-silent`).
- **Real RTOS runtime qualification**: `tests/rtos/runtime/run.sh` exercises FreeRTOS
  (`mps2-an385`), Zephyr (`qemu_cortex_m3`), and Eclipse ThreadX (Linux simulator) with
  preemptive tasks, ISRs, `mpsc_ring`, `logger`, `trace::hooks`, and `flight_recorder`.
- **Fuzzing**: wire framing/parsing, RFC 5424/6587, W3C trace context, flight-recorder recovery,
  journal mount (including structure-aware valid-image corruption), and crash records, plus
  Python atheris harnesses under `fuzz/host`.
- **Soak**: `tools/soak` verifies every record (check word, string payload, per-producer order)
  and requires `attempted == emitted + dropped` and `delivered == emitted` exactly across
  `overload`, `loss-free`, `bursty`, `mixed-priority`, `stalled-consumer`, and
  `multi-subsystem` workloads. A `--self-test 1` mode proves corrupted records are detected.
  Representative overload soak runs (2026-12-07):

  | Run | Duration | Operations | Delivered | Dropped (ring full, counted) | Failures |
  |---|---|---|---|---|---|
  | Release, 3 producers, 1 MiB ring | 35.6 s | 100,000,000 | 46,581,605 | 53,418,395 | 0 |
  | Release, 8 producers, 4 KiB ring | 31.5 s | 100,000,000 | 16,996,928 | 83,003,072 | 0 |
  | Release, 4 producers, 64 KiB ring, timed | 3600 s | 10,929,983,863 | 3,635,395,820 | 7,294,588,043 | 0 |
  | ASan+UBSan, 4 producers, 16 KiB ring | 5.9 s | 10,000,000 | 1,329,774 | 8,670,226 | 0 |

  The high drop share in overload mode is deliberate: producers run flat out against one
  consumer to stress overflow and accounting paths. The 1-hour run crossed 32-bit counter ranges
  through 11 logger epochs.

## 6. Known limitations and risks

Full list: `docs/KNOWN_LIMITATIONS.md`. Key items:

1. **No physical hardware testing:** QEMU emulation and RTOS simulation do not model real cache
   coherency, flash wait states, DMA contention, or physical bus faults.
2. **ARMv6-M scope:** interrupt-masking atomics are single-core only; tracing, metrics, and
   crash capture have not yet been executed on ARMv6-M.
3. **ARMv7-A alignment:** systems running with `SCTLR.A = 1` must clear it before crash capture.
4. **No formal conformance certification:** interoperability is validated against `rsyslogd`,
   Perfetto TraceProcessor, `babeltrace2`, and `opentelemetry-proto` only.

## 7. Recommended next steps

1. Execute `tests/qemu`, `tests/rtos/runtime`, and the acceptance firmware on physical boards
   (Cortex-M4, Cortex-M0+, Cortex-A9) and record hardware results in `docs/CAPABILITIES.md`.
2. Accumulate multi-hour fuzz and soak results via `scheduled.yml` and add an end-to-end
   OTLP collector round-trip test.
3. Add an optional table-driven CRC-32 implementation for targets trading 1 KiB flash for
   higher framing throughput.
