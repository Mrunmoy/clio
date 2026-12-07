# Clio engineering report

Date: 2026-12-07. Branch: `claude/project-thread-bbe7qk` (not merged; no tags or releases).
Version 0.1.0. This report summarises what was built, how it was verified, and what is not
done. Day-by-day detail and every finding are in ENGINEERING_JOURNAL.md.

## 1. Summary

Clio is now an embedded-first C++20 observability library with structured and deferred binary
logging, tracing, metrics, profiling, distributed trace context, a reset-surviving flight
recorder, crash capture (Cortex-M, Cortex-A, POSIX), a power-loss-safe journal, pluggable
sinks, RFC 5424 syslog, and stdio/iostream/syslog(3) compatibility, plus a Python host toolkit
(decode, analyse, crash symbolication, Perfetto/CTF/OTLP export).

The core uses no heap, exceptions, RTTI or OS. Memory is caller-owned and bounded. Compiled-out
instrumentation is proven to cost nothing: generated code is identical to uninstrumented code
on GCC, Clang and arm-none-eabi.

All target results are from QEMU emulation. **No physical hardware was tested.**

| Measure | Result |
|---|---|
| Library code | ~19,000 lines C++/asm in 14 modules; ~12,500 lines of C++ tests; ~6,800 lines Python host tools |
| C++ tests | 364 CTest tests (host-debug), all passing |
| Host-tool tests | 206 pytest tests, all passing (Perfetto TraceProcessor, babeltrace2, opentelemetry-proto validation) |
| Line coverage (host) | 91.6% of `src/` |
| Build matrix | GCC, Clang, ASan+UBSan, TSan, Linux AArch64 (tests under qemu-aarch64), Cortex-M0+/M3/M4/M7/A9 |
| GitHub Actions CI | All 10 jobs green (run 47784461577) |
| Emulated crash capture | 12/12: Cortex-M3/M4/M7 (divide by zero, precise bus fault, undefined instruction) and Cortex-A9 (undefined, data abort, prefetch abort), decoded and symbolicated on the host |
| ARMv6-M | Logging integrity verified on emulated Cortex-M0 with an interrupt producer |
| Elimination | Disabled builds identical to baseline: GCC/Clang -O0/-O2, ARM -O0/-Os |
| Fuzzing | 6 libFuzzer targets × 10 min, ~343M executions, no findings after harness fixes |
| Soak | 1-hour run: 10.9 billion operations, 0 integrity failures, exact loss reconciliation; plus 100M Release, 100M with 8 producers, 10M under ASan |

## 2. Architecture

See ARCHITECTURE.md. Call sites encode a compact binary record (16-byte header, optional
timestamp/context/core, tagged arguments) referencing a dictionary entry that lives only in the
ELF. Records enter a lock-free MPSC ring over caller memory. A caller-driven dispatcher parses
each record once and offers it to non-blocking sinks. Every drop is counted and reported in-band,
so the host can prove a capture complete or list what is missing.

Configuration happens at three levels: deployment profile (`CLIO_PROFILE`), global features and
levels, and per-module levels and features (`clio_register_module`), all resolved in the
preprocessor through one generated header (CONFIGURATION.md). The runtime filter can only narrow
what was compiled in.

## 3. Deliverables by area

| Area | Location | Notes |
|---|---|---|
| Wire format v1 (normative) | docs/EVENT_FORMAT.md, src/core | Independent C++ and Python implementations agree |
| Ring, logger, macros, filter | src/buffer, src/log | Priority reserve, stalled-producer recovery |
| Sinks and dispatcher | src/sinks, src/adapters | Stream/memory/text/callback sinks; UDP/TCP/Unix transports |
| Syslog | src/syslog | RFC 5424 output, strict parser, RFC 5425/5426/6587 framing; rsyslogd interop test |
| Compatibility | src/compat | printf/puts via newlib `_write`, std::cout/cerr/clog, syslog(3) incl. interposition on Linux |
| Tracing, metrics, profiling | src/trace, src/metrics, src/profile | Exports to Perfetto, CTF, OTLP via host tools |
| Distributed | src/distributed | W3C traceparent/tracestate, causal ordering |
| Flight recorder | src/flight_recorder | Self-describing region, survives reset, host-decodable |
| Crash capture | src/crash | Derived from Elysium's design; provenance table in CRASH_CAPTURE.md |
| Journal | src/journal | Power-cut simulation tests on NOR and block devices |
| ARMv6-M atomics | src/core/arch | Interrupt-masking `__atomic_*`, single core |
| Host toolkit | host/clio_tools | `clio dict/decode/analyse/crash/monitor/trace/metrics` |
| Build, presets, packaging | CMakePresets.json, cmake/, tools/ | `find_package(clio)` consumer test; release tarballs + SHA256SUMS |
| CI | .github/workflows | ci.yml (every push), scheduled.yml (fuzz, soak, coverage), release.yml (main only) |
| Specifications | tools/specifications.json, docs/SPECIFICATIONS.md | 16 fetched (RFCs hash-pinned), 5 manual with reasons |
| Docs | README.md, docs/ | 24 documents |

## 4. Footprint and performance

QEMU acceptance firmware on Cortex-M4 (arm-none-eabi-size, bytes; the application is
identical in both builds):

| Build | Flash | .data | .bss | Dictionary (ELF only) | Stack high water |
|---|---|---|---|---|---|
| Full (logging, sinks, stdio/iostream/syslog bridges) | 296,488 | 2,352 | 12,224 | 1,024 | 1,344 |
| release-silent | 285,768 | 1,960 | 6,568 | 0 | 300 |

Most of the flash in both builds is newlib and libstdc++ (iostream). The release-silent build
links no Clio symbols and evaluates no instrumentation arguments.

Host micro-benchmarks (x86-64, Release, indicative only; measured with other jobs running):
CLIO_INFO with 3 integers 67.5 ns, runtime-filtered statement 0.7 ns, ring
reserve+commit+peek+pop 23 ns, COBS+CRC framing of a 48-byte record 205 ns (bitwise CRC).
These are not target cycle counts.

## 5. Validation detail

- **Elimination** (tests/elimination, CTest): baseline, disabled (typed and untyped), selective
  modules, selective levels, runtime filter, full; text/rodata/dictionary sizes, string and
  symbol checks, argument-evaluation counts. Found and fixed a real defect: GCC -O0 treated
  locals as address-taken through the disabled type check.
- **Sanitizers**: ASan+UBSan and TSan over the whole suite. TSan reports one by-design race in
  the flight recorder's overwrite mode (documented, suppressed narrowly).
- **Emulated targets**: tests/qemu/crash (12 cases), tests/qemu/armv6m, examples/qemu_acceptance.
- **Fuzzing**: wire framing/parsing, RFC 5424/6587, W3C trace context, flight-recorder recovery,
  journal mount (structure-aware modes build a valid image and corrupt it), crash records.
  An early campaign was found to be ineffective (libraries not instrumented); fixed and rerun.
- **Soak**: tools/soak verifies every record (check word, per-producer order) and requires
  `attempted == emitted + dropped` and `delivered == emitted` exactly. A self-test confirms
  that a corrupted record is detected. Results on the 4-CPU cloud container (2026-12-07):

  | Run | Duration | Operations | Delivered | Dropped (ring full, counted) | Failures |
  |---|---|---|---|---|---|
  | Release, 3 producers, 1 MiB ring | 35.6 s | 100,000,000 | 46,581,605 | 53,418,395 | 0 |
  | Release, 8 producers, 4 KiB ring | 31.5 s | 100,000,000 | 16,996,928 | 83,003,072 | 0 |
  | Release, 4 producers, 64 KiB ring, timed | 3600 s | 10,929,983,863 | 3,635,395,820 | 7,294,588,043 | 0 |
  | ASan+UBSan, 4 producers, 16 KiB ring | 5.9 s | 10,000,000 | 1,329,774 | 8,670,226 | 0 |

  The high drop share is deliberate: producers run flat out against one consumer, which
  stresses the overflow and accounting paths. The 1-hour run crossed 32-bit counter ranges
  through 11 logger epochs. Eight-hour campaigns were not run in this session.

## 6. Known limitations and risks

Full list: KNOWN_LIMITATIONS.md. The most important:

1. No physical hardware testing; emulation does not model caches, timing, flash or real bus
   faults.
2. ARMv6-M atomics are single-core only; tracing, metrics and crash capture were not run on
   ARMv6-M.
3. Flight recorder overwrite mode has a formal data race under contention (integrity preserved
   by CRC).
4. ARMv7-A systems running with SCTLR.A = 1 must clear it before capture.
5. Journal behaviour past 2^32 records is unspecified.
6. Endurance so far is one 1-hour soak; 8-hour campaigns were not run (scheduled.yml can run up to ~5.5 h per job).
7. flake.nix not evaluated.
8. No conformance certification: interop with rsyslogd, Perfetto, babeltrace2 and
   opentelemetry-proto only.

## 7. Process notes

- The GitHub repository was empty at the start, although the brief described a README.
- The Elysium public repository was not reachable from the cloud session; the supplied archive
  was used read-only and is not committed.
- Parallel subagents could not use separate git worktrees in this environment; four agents
  shared one tree with separate build directories. One agent stopped on an API rate limit and
  its QEMU firmware was finished by hand.
- Long runs were limited by a 4-CPU cloud container and session length; results are reported
  with their actual durations.

## 8. Recommended next steps

1. Run tests/qemu and the acceptance firmware on real boards (one Cortex-M4, one Cortex-M0+,
   one Cortex-A9) and record results in CAPABILITIES.md.
2. Decide on the flight recorder overwrite race: per-record generation check or relaxed atomic
   byte copies.
3. Review the branch and merge to `main` when satisfied; the release workflow will then cut
   v0.1.0 automatically after CI passes.
4. Let scheduled.yml accumulate multi-hour fuzz and soak results; add a babeltrace/OTLP
   collector round trip.
5. Table-driven CRC-32 option for faster framing on parts with flash to spare.
