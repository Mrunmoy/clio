# Testing

| Layer | What | How to run |
|---|---|---|
| Unit and integration (C++) | ~360 GoogleTest cases across all modules, including model checks and multi-threaded stress of the ring, power-cut simulation of the journal, real POSIX signals for crash capture | `tools/build.sh host-debug` |
| Sanitizers | ASan + UBSan, ThreadSanitizer (one documented suppression, tests/tsan.supp) | `tools/build.sh host-sanitizers host-tsan` |
| Second compiler | Clang | `tools/build.sh host-clang` |
| Other architecture | Linux AArch64, all tests under qemu-aarch64 user mode | `tools/build.sh aarch64-linux` |
| Embedded builds | Cortex-M0+/M3/M4/M7/A9 libraries with arm-none-eabi | `tools/build.sh --no-test arm-cortex-m4` |
| Crash capture on emulated targets | Divide-by-zero, precise bus fault, undefined instruction on QEMU mps2-an385/an386/an500 (M3/M4/M7), and undefined instruction, alignment data abort, BKPT prefetch abort on vexpress-a9 (Cortex-A9); record extracted from UART, decoded and symbolicated by the host tool | `tests/qemu/crash/run.sh` |
| ARMv6-M concurrency on an emulated target | Cortex-M0 (QEMU microbit): main loop and SysTick interrupt log into one ring through the interrupt-masking atomics; every record verified, exact accounting, no LDREX/STREX in the image | `tests/qemu/armv6m/run.sh` |
| End-to-end acceptance | Firmware on emulated Cortex-M4: printf, std::clog, syslog, Clio macros, per-module elimination, runtime filtering, forced loss with reconciliation, footprint; built full and release-silent | `examples/qemu_acceptance/run.sh` |
| Compile-time elimination | Baseline vs six configurations, GCC/Clang/arm-none-eabi, code identity and argument evaluation (CTest `clio_elimination`) | `python3 tests/elimination/check.py` |
| Interoperability | RFC 5424 messages accepted by a real rsyslogd (CTest `clio_syslog_rsyslog_interop`) | part of host tests |
| Host tools | 206 pytest tests incl. Hypothesis property tests, Perfetto TraceProcessor, babeltrace2, opentelemetry-proto validation | `cd host && python3 -m pytest` |
| Fuzzing | libFuzzer: frame/record, syslog, W3C trace context, flight-recorder region, journal mount, crash record; atheris harnesses for the Python decoders (fuzz/host) | `tools/fuzz.sh <seconds> <parallel>` |
| Soak / endurance | Multi-producer integrity soak with exact loss reconciliation, Release and ASan | `tools/soak.sh <ops> <seconds>` |
| Packaging | Install, then `find_package(clio)` from a separate project | `tools/package.sh` |

CI (`.github/workflows/ci.yml`) runs all of the above except long fuzz and soak campaigns,
which run daily in `scheduled.yml` together with a coverage report. Results achieved so far,
with dates and durations, are recorded in ENGINEERING_JOURNAL.md.
