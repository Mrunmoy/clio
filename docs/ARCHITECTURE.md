# Architecture

Clio is a set of small static libraries. Applications link only what they use. The core path
(logging into a ring, draining to sinks) needs no OS, no heap, no exceptions and no RTTI. All
memory is supplied by the caller and every queue, table and buffer has a fixed bound.

## Data path

```
 call site                      producer side (any context)           consumer side (one drainer)
 CLIO_INFO("x={}", x)  ─┐
 CLIO_TRACE_SCOPE(...)  ├─► logger ──encode──► mpsc_ring (caller memory) ──► dispatcher.drain()
 printf / std::clog /   │    (wire v1)          reserve / commit / abort        │ parse once
 syslog() bridges     ──┘                                                       ├─► stream sink ─► transport (UART, USB, socket, file)
                                                                                ├─► memory sink
                                                                                ├─► syslog sink (RFC 5424, 5425/5426/6587 framing)
                                                                                └─► text sink / callback sink
 fault handler ──► crash capture ──► retained RAM / journal (persistent) ──► export on next boot
 flight recorder (separate region, survives reset) ──► dump ──► host decode
```

1. **Call site.** A macro checks the compile-time configuration in the preprocessor
   (`CLIO_PP_IS_ONE` on generated `CLIO_MOD_*` macros). Compiled-out sites expand to
   `((void)0)` or an unevaluated `sizeof` type check. Compiled-in sites place a dictionary
   entry (format string, argument signature, file, line) in the `clio_dict` section; the
   record carries only a 32-bit event id.
2. **Runtime filter.** One relaxed atomic load per site decides whether to encode.
3. **Encode.** `clio::log::logger` writes the 16-byte header, optional timestamp/context/core
   fields, and tagged arguments into a stack buffer (`CLIO_MAX_EVENT_SIZE`), then copies it
   into a ring reservation. Records that do not fit are counted, never blocked on.
4. **Ring.** `clio::buffer::mpsc_ring`: lock-free multi-producer reservation (CAS on the head),
   per-slot state word, in-order single-consumer release, priority reserve for high-severity
   records, saturating loss counters, and recovery of reservations abandoned by a producer
   that faulted.
5. **Dispatch.** `clio::sinks::dispatcher::drain()` is caller-driven (idle loop, low-priority
   task, or a host thread). It parses each record once and offers it to every attached sink.
   Sinks never block; a sink that cannot take a record counts it as dropped. Loss is reported
   in-band with loss records so the host can reconcile sequence gaps.
6. **Host.** `clio` (Python, host/clio_tools) reads the ELF dictionary, decodes captures, crash
   records and flight-recorder dumps, symbolicates, and exports to text, JSON, Perfetto, CTF
   and OTLP.

## Modules

| Library | Depends on | Purpose |
|---|---|---|
| `clio::config` | | Generated configuration header |
| `clio::core` | config | Types, status, levels, hashing, clocks, wire v1 encode/decode, COBS, CRC-32 |
| `clio::buffer` (header-only) | core | MPSC ring |
| `clio::log` | buffer, core | Logger, runtime filter, logging macros, session records |
| `clio::sinks` | buffer, core | Dispatcher, stream/memory/text/callback sinks, frame queue, on-device dictionary |
| `clio::trace` | log | Spans, instants, counters, async ops, per-core stacks |
| `clio::metrics` (+ `metrics_export`) | core (log) | Counters, gauges, histograms with fixed buckets |
| `clio::profile` (+ `profile_export`, `profile_host`) | core (log) | Scope timing statistics with a seqlock snapshot |
| `clio::distributed` (+ `distributed_export`) | core (log) | Trace/span ids, W3C traceparent/tracestate, causal clock ordering |
| `clio::flight_recorder` | core | Self-describing record region that survives reset; host decodable |
| `clio::crash` (+ `crash_arch`, `crash_posix`) | core | Fault capture: Cortex-M (ARMv6-M/v7-M/v7E-M), ARMv7-A, POSIX signals; CLCR records |
| `clio::journal` | core | Power-loss-safe append-only journal on flash or block storage |
| `clio::syslog` | sinks | RFC 5424 formatting, strict parser, syslog sink |
| `clio::compat_stdio/iostream/posix_syslog` | log | Route printf/puts, std::cout/cerr/clog and syslog(3) into Clio |
| `clio::adapters_posix` (hosted) | sinks | UDP/TCP/Unix socket transports |

Hosted-only targets (POSIX, iostream host clock, sockets) are built when `CLIO_BUILD_HOSTED`
is on (not for `Generic` targets).

## Design rules

- **Dependency injection.** Clocks (`clock_source`), context (`context_source`), transports,
  storage backends and output functions are passed in. No module reaches for a global device.
- **Caller-owned memory.** Rings, recorder regions, journal scratch and sink staging buffers are
  supplied by the application, so placement (DTCM, retained SRAM, noinit sections) is theirs.
- **No hidden cost.** No heap, exceptions, RTTI or thread-safe statics in the core libraries
  (`-fno-exceptions -fno-rtti -fno-threadsafe-statics`). Hosted adapters may use the OS.
- **Bounded everything.** Fixed limits (see CONFIGURATION.md) and explicit `status` results:
  `no_space`, `would_block`, `truncated`, `corrupt`, and so on. Nothing waits.
- **Self-describing data.** Every capture starts with a session record (format version, build
  id, boot id, clock domains). Dictionary entries live in the ELF, so format strings never
  occupy target memory.
- **Loss is data.** Every dropped record is counted somewhere and reported, so the host can
  prove a capture is complete or say exactly what is missing (`clio analyse`).

## Concurrency model

- Producers: any number of threads, tasks or interrupt handlers on any core with coherent
  memory, using lock-free atomics (requires 32-bit CAS; see KNOWN_LIMITATIONS.md for ARMv6-M).
- Consumer: exactly one drainer per ring.
- Fault context: crash capture and the flight recorder's emergency paths do not take locks,
  do not allocate and use polled, bounded output.

See also: EVENT_FORMAT.md (normative wire format), BUFFERING.md, CONFIGURATION.md,
ELIMINATION.md, and the per-module documents.
