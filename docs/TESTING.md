# Testing

| Layer | What | How to run |
|---|---|---|
| Unit and integration (C++) | 455 GoogleTest/CTest cases across all modules, including ABA/recovery tests, stale-head race regression, journal 32-bit wraparound & power-cut simulation, real POSIX signals for crash capture, and RTOS adapter/concurrency tests | `tools/build.sh debug` |
| Sanitizers | ASan + UBSan, ThreadSanitizer (**zero** suppressions in `tests/tsan.supp`) | `tools/build.sh sanitizers tsan` |
| Second compiler | Clang | `tools/build.sh clang` |
| Other architecture | Linux AArch64, all tests under `qemu-aarch64` user mode | `tools/build.sh arm64` |
| Embedded builds & checks | Cortex-M0+/M3/M4/M7/A9 libraries with `arm-none-eabi`, plus `clio_verify_no_alloc` and `clio_report_footprint` | `tools/build.sh arm` |
| Physical silicon qualification (STM32F407ZGT6) | Bare-metal, FreeRTOS V10.3.1, Eclipse ThreadX, and Zephyr v4.4 on FK407M2-ZGT6 @ 168 MHz (nested `TIM2`/`TIM3` ISRs, DMA2 Stream 7 USART1 binary frames decoded by `clio_tools.wire`, DWT cycle benchmarks, and 8-hour physical endurance) | `tests/hw/stm32f407/flash_and_run.sh` |
| Real RTOS runtime qualification (emulated/sim) | Actual FreeRTOS (ARM Cortex-M3 QEMU `mps2-an385`), Eclipse ThreadX (Linux simulator), and Zephyr (`qemu_cortex_m3`) exercising mixed-priority tasks, hardware/timer ISRs, `mpsc_ring`, `logger`, `trace::hooks`, and `flight_recorder` | `tests/rtos/runtime/run.sh` |
| Crash capture on emulated targets | Divide-by-zero, precise bus fault, undefined instruction on QEMU `mps2-an385`/`an386`/`an500` (M3/M4/M7), and undefined instruction, alignment data abort, BKPT prefetch abort on `vexpress-a9` (Cortex-A9); record extracted from UART, decoded and symbolicated by the host tool | `tests/qemu/crash/run.sh` |
| ARMv6-M concurrency on an emulated target | Cortex-M0 (QEMU `microbit`): main loop and SysTick interrupt log into one ring through the interrupt-masking atomics; every record verified, exact accounting, no LDREX/STREX in the image | `tests/qemu/armv6m/run.sh` |
| End-to-end acceptance | Firmware on emulated Cortex-M4: `printf`, `std::clog`, `syslog`, Clio macros, per-module elimination, runtime filtering, forced loss with reconciliation, footprint; built full and `release-silent` | `examples/qemu_acceptance/run.sh` |
| Compile-time elimination | Baseline vs six configurations, GCC/Clang/`arm-none-eabi`, code identity and argument evaluation (CTest `clio_elimination`) | `python3 tests/elimination/check.py` |
| Interoperability | RFC 5424 messages accepted by a real `rsyslogd` (CTest `clio_syslog_rsyslog_interop`) | part of host tests |
| Host tools | 218 pytest tests incl. Hypothesis property tests, version-sync check, `clio flight`/`clio journal`/`clio crash --format json`, Perfetto TraceProcessor, `babeltrace2`, `opentelemetry-proto` validation | `cd host && python3 -m pytest` |
| Fuzzing | libFuzzer: frame/record, syslog, W3C trace context, flight-recorder region, journal mount, crash record; atheris harnesses for the Python decoders (`fuzz/host`) | `tools/fuzz.sh <seconds> <parallel>` |
| Soak / realistic workloads | Single-logger multi-producer integrity soak (`--seed` deterministic PRNG) across `overload`, `loss-free`, `bursty`, `mixed-priority`, `stalled-consumer`, and `multi-subsystem` modes | `tools/soak.sh <ops> <seconds> [workload]` |
| Packaging | Install, then `find_package(clio)` from a separate project | `tools/package.sh` |

CI (`.github/workflows/ci.yml`) runs all of the above except long fuzz and soak campaigns,
which run daily in `scheduled.yml` together with a coverage report. Results achieved so far,
with dates and durations, are recorded in ENGINEERING_JOURNAL.md.

## Line coverage (host, GCC, 2026-12-07)

From the `host-coverage` preset: lines in `src/` executed by the host test suite. Target-only
code (Cortex-M/A entry stubs and register access, ARMv6-M atomics) is not built on the host and
is exercised by the QEMU tests instead, which are not counted here.

| Module | Lines hit | Coverage |
|---|---|---|
| adapters | 103/146 | 70.5% |
| buffer | 151/156 | 96.8% |
| compat | 256/299 | 85.6% |
| core | 316/360 | 87.8% |
| crash | 1084/1292 | 83.9% |
| distributed | 443/455 | 97.4% |
| flight_recorder | 458/478 | 95.8% |
| journal | 430/457 | 94.1% |
| log | 222/235 | 94.5% |
| metrics | 420/449 | 93.5% |
| profile | 343/349 | 98.3% |
| sinks | 857/937 | 91.5% |
| syslog | 677/690 | 98.1% |
| trace | 255/264 | 96.6% |
| total | 6015/6567 | 91.6% |
