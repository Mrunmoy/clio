# Known limitations

Status as of 2026-12-08 (version 0.1.0, unreleased). Each item says what is affected and what
to do about it. The engineering journal (ENGINEERING_JOURNAL.md) has the history.

## Validation scope

- **No physical hardware has been tested.** All target results come from QEMU system
  emulation (`mps2-an385`/`an386`/`an500` for Cortex-M3/M4/M7, `microbit` for Cortex-M0,
  `lm3s6965evb` for Zephyr `qemu_cortex_m3`, `vexpress-a9` for Cortex-A9), ThreadX Linux
  simulator, and `qemu-aarch64` user mode. Emulation does not model caches, bus faults on real
  memory maps, timing, flash behaviour or multi-core coherence. Treat target support as
  "emulation-validated".
- **Cortex-A9 crash capture** is verified end to end on QEMU `vexpress-a9` (emulated) for
  undefined instruction, data abort and prefetch abort. The data abort is an alignment fault,
  because QEMU's `vexpress-a9` does not abort accesses to unmapped addresses; external aborts
  are untested. Bare-metal ARMv7-A builds pass `-mno-unaligned-access` so capture code remains
  safe with MMU off (`SCTLR.M = 0`) or strict alignment (`SCTLR.A = 1`); `startup.S` also clears
  `SCTLR.A` before calling into newlib.
- **Cortex-M0/M0+ (ARMv6-M)**: logging through the ring is verified on an emulated Cortex-M0
  (QEMU `microbit`, `tests/qemu/armv6m/run.sh`) with an interrupt producer preempting the main
  producer. Tracing, metrics and crash capture have not been run on ARMv6-M.
- **Endurance**: an 8-hour commit-pinned overload soak completed on `3fd0138b1bb0`
  (286,610,726,055 operations, 287 epochs, 53,516,577,460 delivered, 233,094,148,595 dropped
  [81.33% intentional overload], 0 integrity failures). Current `tools/soak` runs a single
  persistent logger without reconstruction (via `take_stats()` / `CLIO_STATS_64BIT`), consumes
  `--seed` deterministically, and qualifies `overload`, `loss-free`, `bursty`, `mixed-priority`,
  `stalled-consumer`, and `multi-subsystem` workloads.

## Functional limitations

- **Cortex-M PRIMASK atomics (`CLIO_ARMV6M_ATOMICS` / `CLIO_CORTEXM_ATOMIC64`) are single-core only.**
  ARMv6-M has no `LDREX`/`STREX` (`CLIO_ARMV6M_ATOMICS=ON` provides 1/2/4/8-byte `__atomic_*`),
  and ARMv7-M / Cortex-M3/M4/M7 has no `LDREXD`/`STREXD` (`CLIO_CORTEXM_ATOMIC64=ON` provides
  8-byte `__atomic_*_8` only, leaving 1/2/4-byte ops as hardware `LDREX`/`STREX`). Both mask
  configurable-priority interrupts via `PRIMASK` and honor supplied memory-order arguments with
  architectural `DMB` barriers and compiler memory clobbers. Restrictions:
  - **Single-core only:** setting `-DCLIO_MULTICORE=ON` or building for non-Cortex-M targets
    is rejected at CMake configure time and `#error` compile time. Multi-core Cortex-M parts
    sharing Clio memory must supply hardware-spinlock `__atomic_*` implementations.
  - **Exception-context restriction:** `PRIMASK` masks IRQ/SysTick/PendSV/SVCall, **not** NMI
    or HardFault. NMI and HardFault handlers must not invoke normal ring/flight-recorder paths
    relying on `PRIMASK` atomics; use Clio's emergency crash path (`clio::crash`) and
    `freeze_from_fault()` instead.
  - **Latency:** masking `PRIMASK` adds a few cycles of interrupt latency per atomic call.
- **Flight recorder `overwrite_oldest` wrap barrier.** Under concurrent multi-producer
  `overwrite_oldest`, wrapping back to offset `0` requires `in_flight == 0` so no producer ever
  writes concurrently to bytes owned by another in-flight producer (zero C++ data races;
  `tests/tsan.supp` has zero flight-recorder suppressions). If a slower producer holds an open
  reservation when the region reaches capacity, a wrapping reservation returns `status::busy`
  and is counted in `dropped` until the in-flight reservation commits or aborts.
- **MPSC ring lock-free `k_empty` stall window.** When `mpsc_ring` is configured with a
  `critical_section`, `reserve()` brackets `cas_reserve` + header publication so preemption
  cannot occur in the `k_empty` window. In lock-free multi-core mode (`cs == nullptr`), a thread
  asynchronously terminated in the 2-instruction window between `cas_reserve` and writing
  `k_reserved` leaves `k_empty` and requires `recover_all()` after global quiescence; any
  producer stalled *after* `reserve()` returns is individually recoverable via `recover_stalled()`.
- **Profiler seqlock under TSan.** The profiler uses `std::atomic_thread_fence`, which TSan
  does not model, so TSan cannot verify that path (GCC needs `-Wno-tsan`).
- **Logger counters** (`emitted`, `dropped`, `truncated`, `priority_dropped`) default to 32-bit
  for constrained targets (configurable to 64-bit via `-DCLIO_STATS_64BIT=ON`). For long-running
  32-bit deployments, call `logger::take_stats()` periodically to atomically snapshot and reset
  counters into external 64-bit accumulators without saturating or reconstructing the logger.
  Record sequence numbers are 32-bit and wrap modulo 2^32 (reconciled by host tools).
- **On-device dictionary lookup** (`clio::sinks` dictionary, used for on-target text output)
  works only when the dictionary is placed in flash with `cmake/clio_dict_alloc.ld`. The
  default INFO placement costs no target memory but is invisible to the device.
- **Disabled call sites with non-copyable argument types** do not compile when
  `CLIO_DISABLED_TYPECHECK=ON` (the default), because the unevaluated check takes arguments by
  value (this keeps generated code identical to uninstrumented code at -O0). All argument
  types Clio encodes are copyable.
- **Installed packages have a fixed module table.** `find_package(clio)` gives the
  configuration the package was built with. Use add_subdirectory or FetchContent for
  per-firmware module configuration.

## Toolchain issues

- **newlib-nano and iostream.** Linking `clio::compat_iostream` with `--specs=nano.specs`
  fails with the Arm GNU toolchain used here; the iostream bridge needs full newlib.
- **gtest death tests under user-mode emulation** must use the "fast" style; emulated test
  runs set `CLIO_EMULATED=1` for that.
- **flake.nix** provides a reproducible Linux dev shell (`nix develop`) including cross toolchains,
  QEMU, `clang-tools`, `babeltrace2`, and Python test dependencies. CI continues to use Ubuntu
  runner packages.

## Conformance

Clio implements the formats it names but has not been certified against any of them:

- RFC 5424 output is checked by Clio's strict parser, by property tests and by an rsyslogd
  interoperability test (rsyslogd from Ubuntu 24.04). RFC 5425 (TLS) framing is implemented;
  TLS itself is left to the transport and is not provided.
- W3C Trace Context parsing follows the Recommendation's rules and is fuzzed; it has not been
  run against the W3C test suite.
- Host-tool exports are checked by loading them with reference implementations: trace JSON
  with Perfetto TraceProcessor, CTF with babeltrace2, OTLP metrics with the
  opentelemetry-proto messages. No OTLP collector or Perfetto UI round trip has been run.
