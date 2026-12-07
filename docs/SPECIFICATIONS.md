# Specifications

Documents Clio implements or relies on. Copies whose licence allows redistribution are
committed in `specs/reference/` (licences listed in its README). Fetch everything freely
available with `tools/fetch_specifications.py` (into the gitignored `specs/downloads/`).
RFC hashes are pinned in tools/specifications.lock.json. The manifest is
tools/specifications.json.

| Document | Used by | Availability |
|---|---|---|
| RFC 5424 The Syslog Protocol | syslog | fetched, sha256 pinned |
| RFC 5425 TLS Transport Mapping for Syslog | syslog, adapters | fetched, sha256 pinned |
| RFC 5426 Transmission of Syslog Messages over UDP | syslog, adapters | fetched, sha256 pinned |
| RFC 6587 Transmission of Syslog Messages over TCP | syslog, adapters | fetched, sha256 pinned |
| RFC 3164 The BSD syslog Protocol (informational, legacy interop) | compat | fetched, sha256 pinned |
| RFC 3339 Date and Time on the Internet: Timestamps | syslog | fetched, sha256 pinned |
| RFC 1952 GZIP (CRC-32 definition used by the frame check) | core | fetched, sha256 pinned |
| W3C Trace Context (Recommendation) | distributed | fetched |
| OpenTelemetry protocol: logs.proto | host_tools | fetched |
| OpenTelemetry protocol: trace.proto | host_tools, distributed | fetched |
| OpenTelemetry protocol: metrics.proto | host_tools, metrics | fetched |
| Perfetto trace_packet.proto | host_tools, trace | fetched |
| Common Trace Format 1.8.3 | host_tools | fetched |
| DWARF Debugging Information Format Version 5 | host_tools, crash | fetched |
| Arm Semihosting specification | tests | fetched |
| POSIX.1-2017 closelog(), openlog(), setlogmask(), syslog() | compat | fetched |
| ARMv7-M Architecture Reference Manual (DDI 0403) | crash | manual: Download is behind Arm's documentation portal and licence acceptance; fetch manually. |
| ARMv6-M Architecture Reference Manual (DDI 0419) | crash | manual: Download is behind Arm's documentation portal and licence acceptance; fetch manually. |
| ARMv7-A/R Architecture Reference Manual (DDI 0406) | crash | manual: Requires an Arm account to download; fetch manually. |
| Cortex-M System Design Kit TRM (DDI 0479), APB UART | examples | manual: Arm documentation portal; fetch manually. Used only by the QEMU examples. |
| Arm Cortex-M7 Processor Technical Reference Manual (DDI 0489) | crash, core | manual: Download is behind Arm's documentation portal and licence acceptance; fetch manually. |
| Cheshire and Baker, Consistent Overhead Byte Stuffing, IEEE/ACM ToN 1999 | core | manual: Publisher paywall; the algorithm is fully specified in docs/EVENT_FORMAT.md. |

Clio's own normative formats: EVENT_FORMAT.md (records, framing, capture files, dictionary)
and CRASH_FORMAT.md (crash records). Conformance status: KNOWN_LIMITATIONS.md.
