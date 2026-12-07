# Clio

Embedded-first observability for C++20: structured and deferred binary logging, tracing,
metrics, profiling, distributed trace context, a flight recorder that survives reset, crash
capture, a power-loss-safe journal, syslog, and drop-in routing for `printf`, `std::clog` and
`syslog(3)`. The host side decodes, symbolicates and exports to Perfetto, CTF and OTLP.

The core needs no OS, heap, exceptions or RTTI. You supply the memory, so every buffer is
bounded and lives where you put it. Anything you compile out costs nothing: the code, strings
and symbols are gone and the arguments are never evaluated
([proof](docs/ELIMINATION.md)).

> Status: 0.1.0, under active development, not released. Target results come from QEMU
> emulation; no physical hardware has been tested yet. See
> [Known limitations](docs/KNOWN_LIMITATIONS.md) and the [capability matrix](docs/CAPABILITIES.md).

## A taste

```cpp
#include "clio/log.hpp"
#include "clio/log/logger.hpp"
#include "clio/buffer/ring.hpp"

alignas(4) static std::uint8_t ring_mem[4096];
static clio::buffer::mpsc_ring ring;
static clio::log::logger logger;

void init_logging()
{
    (void)ring.init(ring_mem, sizeof ring_mem, /*priority_reserve=*/512);
    (void)logger.init(ring, &my_clock);   // inject your clock
    clio::log::install(&logger);
}

void on_packet(unsigned channel, std::size_t bytes)
{
    CLIO_INFO("rx channel={} bytes={}", channel, bytes);  // ~20 bytes on the wire, no format string
    CLIO_EVENT(dma_completed, channel, bytes);
}
```

A sink drains the ring when you choose (idle loop, low-priority task) and sends COBS frames over
UART, USB, a socket or a file. On the host:

```sh
pip install -e host
clio dict firmware.elf                               # extract the dictionary -> firmware.events.json
clio decode -d firmware.events.json capture.bin      # text (or --format json), with file:line
clio analyse -d firmware.events.json capture.bin     # proves completeness or lists what was lost
clio crash --elf firmware.elf dump.txt               # decode and symbolicate a crash record
clio trace -d firmware.events.json capture.bin --format perfetto -o trace.json
```

## Configure per module, at compile time

```cmake
add_subdirectory(clio)
clio_register_module(NAME storage LEVEL DEBUG TARGET storage_service)
clio_register_module(NAME network LEVEL ERROR TRACE OFF TARGET net_stack)
```

Or pick a deployment profile: `-DCLIO_PROFILE=release-silent|release|production|debug|trace`.
See [CONFIGURATION.md](docs/CONFIGURATION.md).

## Build and test

```sh
tools/build.sh                       # host-debug: build + 364 tests
tools/build.sh host-sanitizers host-tsan host-clang aarch64-linux
tools/build.sh --no-test arm-cortex-m4
tests/qemu/crash/run.sh              # real faults on emulated Cortex-M3/M4/M7
examples/qemu_acceptance/run.sh      # end-to-end demo, full vs release-silent
tools/validate.sh                    # everything CI runs
```

Presets are in `CMakePresets.json`. Requirements: CMake ≥ 3.25, Ninja, GCC ≥ 13 or Clang ≥ 17;
for targets `arm-none-eabi-gcc`, `qemu-system-arm`, `aarch64-linux-gnu-g++` and `qemu-user`.

## Documentation

| Topic | Document |
|---|---|
| How it fits together | [ARCHITECTURE](docs/ARCHITECTURE.md), [BUFFERING](docs/BUFFERING.md) |
| Wire and record formats (normative) | [EVENT_FORMAT](docs/EVENT_FORMAT.md), [CRASH_FORMAT](docs/CRASH_FORMAT.md) |
| Configuration and elimination | [CONFIGURATION](docs/CONFIGURATION.md), [ELIMINATION](docs/ELIMINATION.md) |
| Features | [SINKS](docs/SINKS.md), [SYSLOG](docs/SYSLOG.md), [COMPATIBILITY](docs/COMPATIBILITY.md), [TRACING](docs/TRACING.md), [METRICS](docs/METRICS.md), [PROFILING](docs/PROFILING.md), [DISTRIBUTED](docs/DISTRIBUTED.md), [FLIGHT_RECORDER](docs/FLIGHT_RECORDER.md), [CRASH_CAPTURE](docs/CRASH_CAPTURE.md), [JOURNAL](docs/JOURNAL.md) |
| Host tools | [HOST_TOOLS](docs/HOST_TOOLS.md) |
| Quality | [TESTING](docs/TESTING.md), [CAPABILITIES](docs/CAPABILITIES.md), [KNOWN_LIMITATIONS](docs/KNOWN_LIMITATIONS.md), [ENGINEERING_REPORT](docs/ENGINEERING_REPORT.md) |
| References | [SPECIFICATIONS](docs/SPECIFICATIONS.md), [PROVENANCE](docs/PROVENANCE.md) |
| Development log and handover | [ENGINEERING_JOURNAL](docs/ENGINEERING_JOURNAL.md) |

## Licence

MIT. See [LICENSE](LICENSE).
