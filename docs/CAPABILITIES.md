# Capability matrix

What works, where, and how it was verified (2026-12-07). "Emulated" means QEMU; no physical
hardware has been tested. "Builds" means the library compiles for that target with the
release flags but was not run there.

Legend: ✅ verified by running tests · 🟡 builds only · ⬜ not applicable · ❌ not supported

| Capability | Host x86-64 (GCC, Clang) | Linux AArch64 | Cortex-M3/M4/M7 | Cortex-M0+ | Cortex-A9 | Evidence |
|---|---|---|---|---|---|---|
| Structured / deferred binary logging | ✅ | ✅ (qemu-aarch64) | ✅ emulated | ✅ emulated (M0, microbit) | 🟡 | unit tests; QEMU acceptance demo (M4); tests/qemu/armv6m |
| Compile-time elimination | ✅ | ⬜ | ✅ (object code compared) | 🟡 | 🟡 | tests/elimination; release-silent firmware |
| Runtime filtering | ✅ | ✅ | ✅ emulated | 🟡 | 🟡 | unit tests; acceptance demo |
| MPSC ring, loss accounting | ✅ (ASan, TSan, soak 100M) | ✅ | ✅ emulated | ✅ emulated, single core (interrupt-masking atomics) | 🟡 | ring tests, soak, `clio analyse` reconciles |
| Sinks: stream, memory, text, callback | ✅ | ✅ | ✅ emulated (UART) | 🟡 | 🟡 | sink tests; acceptance demo |
| Syslog RFC 5424 + 5425/5426/6587 framing | ✅ (+ rsyslogd interop) | ✅ | 🟡 | 🟡 | 🟡 | parser, property and interop tests; fuzzed |
| stdio / iostream / POSIX syslog bridges | ✅ | ✅ | ✅ emulated (newlib `_write`) | 🟡 | 🟡 | compat tests; acceptance demo |
| Tracing (spans, instants, counters, async) | ✅ | ✅ | 🟡 | 🟡 (atomics provided, not run) | 🟡 | trace tests; Perfetto/CTF export tests |
| Metrics | ✅ | ✅ | 🟡 | 🟡 (atomics provided, not run) | 🟡 | metrics tests; OTLP export validated |
| Profiling | ✅ | ✅ | 🟡 | 🟡 | 🟡 | profile tests |
| Distributed tracing (W3C Trace Context) | ✅ | ✅ | 🟡 | 🟡 | 🟡 | tests; fuzzed |
| Flight recorder (survives reset) | ✅ | ✅ | 🟡 | 🟡 (CS-only build) | 🟡 | tests incl. concurrency; fuzzed recovery |
| Crash capture | ✅ POSIX signals | ✅ | ✅ emulated, 9/9 faults | 🟡 entry stub only | ✅ emulated, 3/3 faults (vexpress-a9) | tests/qemu/crash; symbolicated by `clio crash` |
| Persistent journal (power-loss safe) | ✅ (simulated flash/block) | ✅ | 🟡 | 🟡 | 🟡 | power-loss simulation tests; fuzzed mount |
| Host tools: decode, crash, symbolicate, monitor | ✅ | ⬜ | ⬜ | ⬜ | ⬜ | 206 pytest tests |
| Exports: Perfetto JSON, CTF, OTLP | ✅ | ⬜ | ⬜ | ⬜ | ⬜ | TraceProcessor, babeltrace2, opentelemetry-proto |
| Install + `find_package(clio)` | ✅ | ✅ (package built) | ✅ (package built) | ⬜ | ⬜ | tools/package.sh consumer test |

Sanitizers and analysis on the host: ASan + UBSan (all tests), TSan (all tests; one
documented suppression), Clang build, libFuzzer on six decoders, Python fuzzers (atheris
harnesses in fuzz/host).
