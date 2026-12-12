<p align="center">
  <img src="assets/banner.png" alt="Clio — Embedded-First C++20 Observability & Diagnostics" width="100%">
</p>

<p align="center">
  <a href="https://github.com/Mrunmoy/clio/actions/workflows/ci.yml"><img src="https://github.com/Mrunmoy/clio/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="https://github.com/Mrunmoy/clio/releases"><img src="https://img.shields.io/github/v/release/Mrunmoy/clio?label=release" alt="Release"></a>
  <img src="https://img.shields.io/badge/C%2B%2B-20-blue" alt="C++20">
  <img src="https://img.shields.io/badge/heap%20alloc-0%20bytes-brightgreen" alt="Zero Heap Alloc">
  <img src="https://img.shields.io/badge/platforms-Cortex--M0%2B%20%7C%20M3%20%7C%20M4%20%7C%20M7%20%7C%20A9%20%7C%20AArch64%20%7C%20x86--64-informational" alt="Platforms">
  <img src="https://img.shields.io/badge/sanitizers-ASan%20%2B%20UBSan%20%2B%20TSan-brightgreen" alt="Sanitizers">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="License: MIT"></a>
</p>

Embedded-first observability for C++20: structured and deferred binary logging, tracing,
metrics, profiling, distributed trace context, a flight recorder that survives reset, crash
capture, a power-loss-safe journal, RFC 5424 syslog, and drop-in routing for `printf`,
`std::clog`, and `syslog(3)`. The host toolkit decodes, symbolicates, and exports to
Perfetto, CTF, and OTLP.

The core requires no OS, heap, exceptions, or RTTI. All buffers are caller-owned and bounded.
Compiled-out instrumentation evaluates no arguments, emits no strings or dictionary entries,
and produces object code identical to an uninstrumented build ([proof](docs/ELIMINATION.md)).

> **Qualification status (v0.1.2):**
> - **Physical silicon qualification (STM32F407ZGT6 @ 168 MHz, FK407M2-ZGT6):** Verified across bare-metal, FreeRTOS V10.3.1 (`ARM_CM4F`), Eclipse ThreadX (`cortex_m4/gnu`), and Zephyr v4.4 (`black_f407zg_pro` overlay), including nested hardware timer ISRs, DMA2 Stream 7 UART binary transport decoded by `clio_tools.wire`, DWT cycle benchmarks, and an 8-hour continuous physical mixed-diagnostics endurance run (`1.69B` ops, `14.35M` nested ISRs, `7,680/7,680` host-decoded binary records, `0` failures).
> - **QEMU target emulation:** Verified on emulated Cortex-M0, M3, M4, M7, and Cortex-A9 (crash capture, ARMv6-M atomics, M4 acceptance, RTOS runtime).
> - **Host & endurance qualification:** 455 C++ CTest cases (GCC, Clang, ASan/UBSan, TSan with 0 suppressions), 218 Python pytest cases, and an 8-hour host mixed-workload endurance run (`188.0B` ops, `0` failures).
>
> See [Known limitations](docs/KNOWN_LIMITATIONS.md) and the [capability matrix](docs/CAPABILITIES.md).

## Complete working example

Every buffer is caller-owned and every `init()` / `attach()` return status is checked explicitly:

```cpp
#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/log/logger.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/text_sink.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace
{

std::uint64_t read_ticks(void* ctx) noexcept
{
    auto* ticks = static_cast<std::uint64_t*>(ctx);
    return ++(*ticks);
}

clio::status write_stdout(void*, const char* text, std::size_t len) noexcept
{
    return std::fwrite(text, 1, len, stdout) == len ? clio::status::ok : clio::status::io_error;
}

} // namespace

int main()
{
    alignas(8) static std::uint8_t ring_mem[4096];
    static char line_buf[256];

    std::uint64_t tick_counter = 0;
    const clio::clock_source clock{
        .read = &read_ticks,
        .ctx = &tick_counter,
        .domain = {.id = 1, .kind = clio::clock_kind::monotonic, .frequency_hz = 1'000'000},
    };

    clio::buffer::mpsc_ring ring;
    if (ring.init(ring_mem, sizeof ring_mem, /*priority_reserve=*/512) != clio::status::ok)
    {
        return 1;
    }

    clio::log::logger logger;
    if (logger.init(ring, &clock) != clio::status::ok)
    {
        return 1;
    }

    clio::sinks::dispatcher disp;
    if (disp.init(ring) != clio::status::ok)
    {
        return 1;
    }

    clio::sinks::text_sink sink;
    if (sink.init({.write = &write_stdout, .ctx = nullptr}, line_buf, sizeof line_buf) !=
        clio::status::ok)
    {
        return 1;
    }

    if (disp.attach(sink) != clio::status::ok)
    {
        return 1;
    }

    clio::log::install(&logger);

    const unsigned channel = 2;
    const std::size_t bytes = 64;
    CLIO_INFO("rx channel={} bytes={}", channel, bytes);  // binary record; format string stays in ELF
    CLIO_EVENT(dma_completed, channel, bytes);

    disp.drain(16);
    clio::log::install(nullptr);
    return 0;
}
```

For deferred binary transport, attach a `clio::sinks::stream_sink` to emit COBS+CRC-32 frames
over UART, USB, a socket, or a file, then decode on the host:

```sh
pip install -e host
clio dict firmware.elf                               # extract dictionary -> firmware.events.json
clio decode -d firmware.events.json capture.bin      # text (or --format json), with file:line
clio analyse -d firmware.events.json capture.bin     # proves completeness or lists exact drops
clio crash --elf firmware.elf dump.txt               # decode and symbolicate a crash record
clio trace -d firmware.events.json capture.bin --format perfetto -o trace.json
```

## Quick Start

### Consume Clio in a CMake project

```cmake
add_subdirectory(clio) # or find_package(clio REQUIRED) after install

clio_register_module(NAME storage LEVEL DEBUG TARGET storage_service)
clio_register_module(NAME network LEVEL ERROR TRACE OFF TARGET net_stack)

target_link_libraries(my_app PRIVATE clio::log clio::sinks)
```

Or select a deployment profile globally:
`-DCLIO_PROFILE=release-silent|release|production|debug|trace` (see [CONFIGURATION.md](docs/CONFIGURATION.md)).

### Build, test, and validate

All presets live in `CMakePresets.json`. Requirements: CMake >= 3.25, Ninja, GCC >= 13 or
Clang >= 17; for target builds and emulation: `arm-none-eabi-gcc`, `qemu-system-arm`,
`aarch64-linux-gnu-g++`, and `qemu-aarch64` (all provided by `nix develop`).

```sh
./tools/build.sh                                      # host-debug: build + ~437 C++ tests
./tools/build.sh host-sanitizers host-tsan host-clang # ASan+UBSan, TSan (0 suppressions), Clang
./tools/build.sh aarch64-linux                        # Linux AArch64 tests under qemu-aarch64
./tools/build.sh --no-test arm-cortex-m4              # Cortex-M4 build + zero-alloc verification
./tools/format.sh --check                             # verify clang-format compliance
(cd host && python3 -m pytest)                        # 217+ host Python tests
./tools/validate.sh                                   # full local validation matrix
./tools/release.sh next-version                       # query next patch release tag (CI helper)
```

Target emulation and RTOS runtime suites:

```sh
tests/qemu/crash/run.sh          # 12/12 emulated faults (Cortex-M3/M4/M7 + Cortex-A9)
tests/qemu/armv6m/run.sh         # Cortex-M0 interrupt-masking atomics on QEMU microbit
examples/qemu_acceptance/run.sh  # Cortex-M4 end-to-end demo (full vs release-silent)
tests/rtos/runtime/run.sh        # FreeRTOS, ThreadX, and Zephyr real RTOS runtime tests
```

## Verification summary

| Environment | Scope | Evidence |
|---|---|---|
| **Physical silicon (STM32F407ZGT6)** | Bare-metal, FreeRTOS, ThreadX, Zephyr, DMA2 UART, DWT benchmarks, 8h endurance | FK407M2-ZGT6 @ 168 MHz (`tests/hw/stm32f407/`): all 4 kernels PASS (`0` heap symbols in native/FreeRTOS/ThreadX, `0` wire/CRC errors decoded by `clio_tools.wire`); 8h physical endurance PASS (`1,690,360,077` ops, `14,347,804` nested ISRs, `7,680/7,680` host-decoded binary records, `0` failures) |
| **Host (x86-64, AArch64)** | Unit, integration, sanitizers, fuzz, 8h soak, host CLI | 454 C++ CTest cases (GCC, Clang, ASan+UBSan, TSan with **0** suppressions in `tests/tsan.supp`), 217+ Python pytest cases (Perfetto TraceProcessor, `babeltrace2`, `opentelemetry-proto`), 6 libFuzzer targets + Python fuzzers, 8h mixed-workload soak (`188.0B` ops, `0` failures) |
| **QEMU target emulation** | Fault capture, ARMv6-M concurrency, M4 acceptance | 12/12 crash capture cases (Cortex-M3/M4/M7 + Cortex-A9), ARMv6-M SysTick+main concurrency (`microbit`), Cortex-M4 full vs `release-silent` acceptance |
| **RTOS runtime / emulation** | Preemptive tasks, ISRs, trace hooks, flight recorder | Physical STM32F407ZGT6 (FreeRTOS, ThreadX, Zephyr) + QEMU (`mps2-an385`, `qemu_cortex_m3`) and ThreadX Linux simulator |
| **Benchmarks** | Silicon DWT cycles + host micro-benchmarks | Physical STM32F407ZGT6 @ 168 MHz DWT (`clio::logger::emit` avg `2,186 cyc` / `13.01 us`, `65.8k rec/s`, PRIMASK 64-bit CAS `73 cyc` / `434 ns`, DMA2 USART1 `11,481 B/s`) + x86-64 host numbers in [ENGINEERING_REPORT.md](docs/ENGINEERING_REPORT.md) |

## Documentation

| Topic | Document |
|---|---|
| How it fits together | [ARCHITECTURE](docs/ARCHITECTURE.md), [BUFFERING](docs/BUFFERING.md) |
| Wire and record formats (normative) | [EVENT_FORMAT](docs/EVENT_FORMAT.md), [CRASH_FORMAT](docs/CRASH_FORMAT.md) |
| Configuration and elimination | [CONFIGURATION](docs/CONFIGURATION.md), [ELIMINATION](docs/ELIMINATION.md) |
| Features | [SINKS](docs/SINKS.md), [SYSLOG](docs/SYSLOG.md), [COMPATIBILITY](docs/COMPATIBILITY.md), [TRACING](docs/TRACING.md), [METRICS](docs/METRICS.md), [PROFILING](docs/PROFILING.md), [DISTRIBUTED](docs/DISTRIBUTED.md), [FLIGHT_RECORDER](docs/FLIGHT_RECORDER.md), [CRASH_CAPTURE](docs/CRASH_CAPTURE.md), [JOURNAL](docs/JOURNAL.md) |
| Host tools | [HOST_TOOLS](docs/HOST_TOOLS.md) |
| Quality & qualification | [TESTING](docs/TESTING.md), [CAPABILITIES](docs/CAPABILITIES.md), [KNOWN_LIMITATIONS](docs/KNOWN_LIMITATIONS.md), [ENGINEERING_REPORT](docs/ENGINEERING_REPORT.md) |
| Standards & contributing | [CODING_STANDARD](docs/CODING_STANDARD.md), [CONTRIBUTING](CONTRIBUTING.md), [AGENTS](AGENTS.md) |
| References & provenance | [SPECIFICATIONS](docs/SPECIFICATIONS.md), [PROVENANCE](docs/PROVENANCE.md) |
| Engineering log | [ENGINEERING_JOURNAL](docs/ENGINEERING_JOURNAL.md) |

## Licence

MIT. See [LICENSE](LICENSE).
