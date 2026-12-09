# Clio Examples

Self-contained examples covering Clio's logging, structured events, filtering, elimination,
buffering, compatibility bridges, transports, tracing, metrics, profiling, flight recording,
crash capture, persistent journaling, RTOS integration, and installed-package consumption.

## Build & Run All Host Examples

```bash
cmake --preset host-debug
cmake --build --preset host-debug --target examples
ctest --test-dir build/host-debug -L examples --output-on-failure
```

## Example Index

| Directory | Capability | Platform | Build / Run | Host-Tool Workflow |
| :--- | :--- | :--- | :--- | :--- |
| `01_minimal_logging/` | Static ring, session record, text & binary capture | Host / Embedded | `clio_example_01_minimal_logging [/tmp/min.cap]` | `python3 -m clio_tools dict <elf> -o d.json` & `decode /tmp/min.cap -d d.json` |
| `02_structured_deferred/` | `CLIO_EVENT`, typed binary args, deferred formatting | Host / Embedded | `clio_example_02_structured_deferred` | Inspect binary records before consumer `text_sink` formatting |
| `03_filtering/` | Compile-time, runtime global/module, 1-in-N sampling | Host / Embedded | `clio_example_03_filtering` | Verifies zero evaluation for filtered call sites |
| `04_elimination/` | Complete elimination (`CLIO_ENABLE=0` / `release-silent`) | Host / Embedded | `clio_example_04_elimination` | `nm -C <elf> \| grep -i clio` (zero symbols, zero arg evals) |
| `05_mpsc_priority/` | Multi-producer threads + `priority_reserve` headroom | Host POSIX | `clio_example_05_mpsc_priority` | Verifies ERROR/CRITICAL delivery under INFO flood |
| `06_backpressure_loss/` | Drop-newest backpressure, `take_stats()`, loss records | Host / Embedded | `clio_example_06_backpressure_loss` | Verifies exact ring/logger/sink drop counters & loss records |
| `07_std_compat/` | `printf`, `std::clog`, and `syslog(3)` into Clio | Host Linux | `clio_example_07_std_compat` | Routes all three into one ring and drains via raw fd writer |
| `08_transports_sinks/` | UART, USB CDC, file, and UDP loopback `stream_sink`s | Host Linux | `clio_example_08_transports_sinks` | Exercises short-writes, reconnect resync `0x00`, and UDP datagrams |
| `09_tracing_distributed/` | Binary trace spans + W3C `traceparent`/`tracestate` | Host / Embedded | `clio_example_09_tracing_distributed [/tmp/t.cap]` | `python3 -m clio_tools trace /tmp/t.cap -d d.json --format perfetto\|ctf` |
| `10_metrics_profiling/` | Counter, gauge, high-water, histogram + `CLIO_PROFILE_SCOPE` | Host | `clio_example_10_metrics_profiling` | Exports Metric (kind 5) and Profile (kind 9) records |
| `11_flight_recorder/` | Triggering, post-trigger freeze, warm-reset recovery | Host / Embedded | `clio_example_11_flight_recorder` | Verifies frozen & un-frozen `attach()` recovery over retained RAM |
| `12_crash_capture/` | Emergency store, fault capture, text/hex dump, recovery | Host / Embedded | `clio_example_12_crash_capture [/tmp/c.clcr]` | `python3 -m clio_tools crash /tmp/c.clcr [--elf fw.elf]` |
| `13_persistent_journal/` | NOR flash journal + mid-write power-loss recovery | Host / Embedded | `clio_example_13_persistent_journal` | Recovers committed records, seals torn block, exports `CLIOCAP1` |
| `14_rtos_integration/` | FreeRTOS, ThreadX, and Zephyr adapter reference wiring | FreeRTOS / ThreadX / Zephyr | Reference sources (see `README.md`) | Run real-kernel suite via `./tests/rtos/runtime/run.sh` |
| `15_continuous_daq/` | End-to-end DAQ: log + metrics + profile + FR + journal | Host | `clio_example_15_continuous_daq` | Combines all observability subsystems with static storage |
| `16_installed_consumer/` | Standalone project using `find_package(clio REQUIRED)` | Host | See `16_installed_consumer/README.md` | Verifies installed CMake package & `clio::*` exported targets |
| `qemu_acceptance/` | Bare-metal Cortex-M3 QEMU acceptance firmware | `arm-none-eabi` + QEMU | `./examples/qemu_acceptance/run.sh` | Full target-to-host acceptance verification |
