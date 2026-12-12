# Capability matrix

What works, where, and how it was verified (2026-12-12). "Physical" means real STM32F407ZGT6
silicon (FK407M2-ZGT6 @ 168 MHz, `tests/hw/stm32f407/`). "Emulated" means QEMU. "Builds" means
the library compiles for that target with the release flags but was not run there.

Legend: ✅ verified by running tests · 🟡 builds only · ⬜ not applicable · ❌ not supported

| Capability | Host x86-64 (GCC, Clang) | Linux AArch64 | Cortex-M3/M4/M7 | Cortex-M0+ | Cortex-A9 | Evidence |
|---|---|---|---|---|---|---|
| Structured / deferred binary logging | ✅ | ✅ (qemu-aarch64) | ✅ physical M4 + emulated M3/M4/M7 | ✅ emulated (M0, microbit) | 🟡 | unit tests; physical STM32F407 (`tests/hw/stm32f407`); QEMU acceptance demo (M4) |
| Compile-time elimination | ✅ | ⬜ | ✅ (object code compared) | 🟡 | 🟡 | `tests/elimination`; `release-silent` firmware |
| Runtime filtering (incl. sampling) | ✅ | ✅ | ✅ emulated | 🟡 | 🟡 | unit tests; acceptance demo |
| MPSC ring, ABA-hardened, loss accounting | ✅ (ASan, TSan, 8h mixed soak on `39ab6694a02e`) | ✅ | ✅ physical M4 (8h endurance `1.69B` ops + FreeRTOS/ThreadX/Zephyr) | ✅ emulated, single core (interrupt-masking atomics) | 🟡 | ring ABA/recovery tests, host & physical 8h endurance, `clio analyse` |
| Sinks: stream, memory, text, callback | ✅ | ✅ | ✅ physical M4 (USART1 + DMA2 Stream 7) + emulated | 🟡 | 🟡 | sink tests; physical STM32F407 host-decoded stream; acceptance demo |
| Syslog RFC 5424 + 5425/5426/6587 framing | ✅ (+ rsyslogd interop) | ✅ | 🟡 | 🟡 | 🟡 | parser, property and interop tests; fuzzed |
| stdio / iostream / POSIX syslog bridges | ✅ | ✅ | ✅ emulated (newlib `_write`) | 🟡 | 🟡 | compat tests; acceptance demo |
| Tracing (spans, instants, counters, async) | ✅ | ✅ | ✅ emulated (FreeRTOS/Zephyr hooks) | 🟡 (atomics provided, not run) | 🟡 | trace tests; real RTOS runtime tests; Perfetto/CTF export |
| Metrics | ✅ | ✅ | 🟡 | 🟡 (atomics provided, not run) | 🟡 | metrics tests; multi-subsystem soak; OTLP export validated |
| Profiling | ✅ | ✅ | 🟡 | 🟡 | 🟡 | profile tests; multi-subsystem soak |
| Distributed tracing (W3C Trace Context) | ✅ | ✅ | 🟡 | 🟡 | 🟡 | tests; fuzzed |
| Flight recorder (survives reset, race-free) | ✅ (ASan, TSan 0 suppressions) | ✅ | ✅ emulated (FreeRTOS/Zephyr) | 🟡 (CS-only build, 0 `__atomic_*`) | 🟡 | concurrency tests (TSan clean); real RTOS tests; fuzzed recovery |
| Crash capture | ✅ POSIX signals | ✅ | ✅ emulated, 9/9 faults | 🟡 entry stub only | ✅ emulated, 3/3 faults (`vexpress-a9`) | `tests/qemu/crash`; symbolicated by `clio crash` |
| Persistent journal (power-loss safe, 32-bit wrap) | ✅ (simulated flash/block) | ✅ | 🟡 | 🟡 | 🟡 | power-loss & 32-bit wraparound tests; multi-subsystem soak; fuzzed mount |
| RTOS adapters & runtime qualification | ✅ ThreadX (Linux sim) | ⬜ | ✅ physical M4 (FreeRTOS, ThreadX, Zephyr) + QEMU | 🟡 | 🟡 | `tests/hw/stm32f407/` + `tests/rtos/runtime/run.sh` + `clio_rtos_tests` |
| Host tools: decode, crash (text/JSON), flight, journal, monitor | ✅ | ⬜ | ⬜ | ⬜ | ⬜ | 217+ pytest tests + live STM32F407 binary decode (`7,680` frames) |
| Exports: Perfetto JSON, CTF, OTLP | ✅ | ⬜ | ⬜ | ⬜ | ⬜ | TraceProcessor, `babeltrace2`, `opentelemetry-proto` |
| Install + `find_package(clio)` + zero-alloc check | ✅ | ✅ (package built) | ✅ (package built, 0 alloc symbols) | 🟡 | 🟡 | `tools/package.sh` consumer test; `clio_verify_no_alloc` |

Sanitizers and analysis on the host: ASan + UBSan (all tests), TSan (all tests; **zero**
suppressions in `tests/tsan.supp`), Clang build, libFuzzer on six decoders, Python fuzzers
(atheris harnesses in `fuzz/host`).
