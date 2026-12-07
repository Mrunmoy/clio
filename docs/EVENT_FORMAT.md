# Clio record format, version 1

This is the normative description of everything Clio puts on a wire, in a capture file, in a
flight-recorder region or in a dictionary. Implementations: `src/core/wire.cpp` (device) and
`host/clio_tools/wire.py` (host, written independently from this document).

## Conventions

- Integers are little-endian. No field depends on compiler struct layout or alignment.
- `ULEB128` is unsigned LEB128, at most 10 bytes, value at most 2^64-1. Longer encodings are
  malformed.
- `zigzag` is `(v << 1) ^ (v >> 63)` encoded as ULEB128.

## Record

```
offset size field
0      1    kind          1 log, 2 event, 3 text, 4 trace, 5 metric, 6 loss, 7 session,
                          8 crash, 9 profile. Other values: malformed.
1      1    flags         bit0 timestamp, bit1 context, bit2 core, bit3 truncated,
                          bit4 interrupt context, bits5-7 reserved (ignored by readers)
2      1    level         0 TRACE .. 8 EMERGENCY (see below)
3      1    argc          number of tagged arguments in the argument area
4      2    module        module identity (see Identities)
6      2    body_len      bytes following this 16-byte header
8      4    event_id      dictionary identity (see Identities); 0 for session/loss records
12     4    sequence      per-logger sequence number, wraps modulo 2^32
16     ...  optional fields, in this order, present when the flag is set:
              timestamp: u64 ticks, u8 clock domain id      (flag bit0)
              context:   u32 context id                       (flag bit1)
              core:      u8 core id                           (flag bit2)
...    ...  argument area: `argc` tagged arguments
```

A record is valid only if `body_len` fits the input and every optional field fits `body_len`.
Bytes after the last argument and before `16 + body_len` are not allowed by writers; readers
report them as trailing data.

Levels: 0 TRACE, 1 DEBUG, 2 INFO, 3 NOTICE, 4 WARNING, 5 ERROR, 6 CRITICAL, 7 ALERT,
8 EMERGENCY. Mapping to RFC 5424 severity: EMERGENCY 0, ALERT 1, CRITICAL 2, ERROR 3, WARNING 4,
NOTICE 5, INFO 6, DEBUG and TRACE 7.

Level and module of records that are not log statements:

| kind | level | module |
|---|---|---|
| 3 text (stdio, iostream, syslog bridges) | level of the source (stdout INFO, stderr/clog ERROR, syslog priority mapped) | the bridge's module |
| 4 trace | 0 TRACE | the trace point's module |
| 5 metric, 9 profile | 2 INFO | the metric's or scope's module |
| 6 loss | 4 WARNING | 0 |
| 7 session | 3 NOTICE | 0 |
| 8 crash | 8 EMERGENCY | 0 |

Module id 0 is never produced by the identity hash (see Identities), so it unambiguously marks
records that belong to Clio itself.

### Sequence numbers

Each logger assigns `sequence` with an atomic increment **before** reserving buffer space, so a
record rejected for lack of space leaves a gap. Host tools report gaps per (session, logger
stream) as missing records. With several producers the order of sequence numbers can differ
from buffer order by the number of concurrently preempted producers; tools sort within a bounded
window before declaring a gap.

The header carries no stream id. A capture holds the records of one logger per session (one
sequence stream); a system with several loggers writes them to separate captures or starts a
new session for each. Loss records take their sequence number from the same logger, so they
appear in the stream they describe.

### Tagged arguments

| tag  | type        | value encoding                                       | dictionary char |
|------|-------------|------------------------------------------------------|-----------------|
| 0x01 | bool        | u8 0 or 1                                            | `b` |
| 0x02 | unsigned    | ULEB128                                              | `u` |
| 0x03 | signed      | zigzag                                               | `i` |
| 0x04 | float       | IEEE-754 binary32                                    | `f` |
| 0x05 | double      | IEEE-754 binary64                                    | `d` |
| 0x06 | string      | ULEB128 length, bytes (UTF-8 expected, not verified) | `s` |
| 0x07 | bytes       | ULEB128 length, bytes                                | `B` |
| 0x08 | enumeration | zigzag of the underlying value                       | `e` |
| 0x09 | pointer     | ULEB128 address; diagnostic only, never an identity  | `p` |
| 0x0A | char        | u8                                                   | `c` |

Strings and byte arguments are copied into the record, bounded by `CLIO_MAX_STRING_ARG`; a cut
sets the truncated flag. Arguments that would exceed `CLIO_MAX_EVENT_SIZE` are omitted from the
end, `argc` counts only those present, and the truncated flag is set. Nothing in a record
references memory outside the record.

## Identities

- **Module id**: `h = FNV-1a-32(module name bytes)`; `id = (h >> 16) ^ (h & 0xFFFF)`; an id of 0
  becomes 1. Module names are application-defined C identifiers.
- **Event id**: FNV-1a-32 over the byte sequence
  `kind (1 byte) || level (1 byte) || module name || 0x00 || text || 0x00 || signature`,
  where text is the format string (log), event name (event) or trace point name (trace) and
  signature is the dictionary type characters of the arguments.

Event ids therefore stay stable while module, level, text and argument types stay the same, and
change when any of them changes. File and line are not part of the identity. Two call sites with
identical identity inputs share an id and a meaning. Different identity inputs that hash to the
same id are a **collision**; `clio dict` rejects the dictionary and names both sites.

## Dictionary entries

Every enabled call site emits one entry into the ELF section `clio_dict`:

```
0  4  magic "CLD1"
4  2  entry length including magic
6  1  kind
7  1  level
8  4  event id
12 2  module id
14 2  line (0 if source locations are disabled; saturates at 65535)
16 1  argc
17 .. NUL-terminated strings: module name, text, file name (empty if disabled),
      signature (argc characters), field names (comma-separated argument text for events)
```

Entries may be separated by alignment padding; readers scan for the magic.

Text placeholders: each `{}` in the text is replaced by the next argument, in order. `{{` and
`}}` are literal braces. Readers show surplus arguments after the text and mark a placeholder
without an argument as missing (expected when the record is flagged truncated).

Bridge text records (kind 3) use one dictionary entry per (module, level): text `{}`, empty
file name, line 0, signature `s`. Their event id is computed from those values like any other. On targets the
section is placed with the `INFO` type (`cmake/clio_dict.ld`) so it occupies no target memory.
Host tools extract it from the ELF; the dictionary is bound to a build by the GNU build-id note
when present.

## Session record

`kind = 7`, `event_id = 0`. Arguments: `u format_version`, `B build_id`, `u boot_id`, then for
each clock domain six `u` arguments: `id, clock_kind, sync_state, counter_bits, frequency_hz,
uncertainty_ns` (`uncertainty_ns = 0xFFFFFFFF` = unknown). A capture without a session record has
no time base; tools report sequence order only and never invent wall-clock times.

## Loss record

`kind = 6`, `event_id = 0`. Arguments are `u` pairs `(counter id, value)`. Counter ids:
1 ring dropped (no space), 2 ring dropped (too large), 3 logger dropped, 4 truncated,
5 sink dropped, 6 sink failed, 7 aborted reservations, 8 abandoned reservations. Counters saturate
at 2^32-1 and never wrap; a saturated counter means "at least".

Values are cumulative since the dispatcher (or logger) started, not deltas: a reader uses the
latest value of each counter in a session. Records that the dispatcher popped while no sink was
attached are counted under 5 (sink dropped). A loss record is emitted only while at least one
sink is attached, so it is never itself lost to the same condition it reports.

## Trace record

`kind = 4`. The first argument is `u op`; the rest depend on `op`:

| op | meaning            | further arguments                         |
|----|--------------------|-------------------------------------------|
| 1  | span begin         | `u span_id, u parent_span_id`             |
| 2  | span end           | `u span_id`                               |
| 3  | instant            | user arguments                            |
| 4  | counter            | `i value`                                 |
| 5  | async begin        | `u correlation_id`                        |
| 6  | async end          | `u correlation_id`                        |
| 16 | task switch in     | `u task_id`                               |
| 17 | task switch out    | `u task_id, u reason`                     |
| 18 | task create        | `u task_id, s name, u priority`           |
| 19 | task delete        | `u task_id`                               |
| 20 | interrupt enter    | `u irq`                                   |
| 21 | interrupt exit     | `u irq`                                   |
| 22 | block              | `u task_id, u object_id`                  |
| 23 | wakeup             | `u task_id, u object_id`                  |
| 24 | lock acquire       | `u object_id`                             |
| 25 | lock release       | `u object_id`                             |
| 26 | queue send         | `u object_id, u depth`                    |
| 27 | queue receive      | `u object_id, u depth`                    |
| 28 | DMA submit         | `u channel, u correlation_id, u bytes`    |
| 29 | DMA complete       | `u channel, u correlation_id, u status`   |
| 30 | timer expire       | `u timer_id`                              |
| 31 | state change       | `u machine_id, u state`                   |
| 32 | deferred run       | `u work_id`                               |
| 40 | distributed span   | `B trace_id(16), u span_id, u parent_span_id, u flags` |

`event_id` names the trace point (dictionary kind 4). Span ids are unique per (session, core)
while open. A span begin without end is **incomplete**; tools show it as open-ended, never with an
invented end time.

## Metric record

`kind = 5`. Arguments: `u metric_type` (1 counter, 2 up-down, 3 gauge, 4 histogram,
5 min-max, 6 high-water), then:

- counter / up-down / gauge / high-water: `i value`, `u flags` (bit0 saturated)
- min-max: `i min, i max, u count`
- histogram: `u count, i sum, u bucket_count`, then `bucket_count` pairs `i upper_bound, u count`;
  the last bucket's bound is the overflow bucket and carries `INT64_MAX`.

`event_id` is the metric's dictionary identity (kind 5, text = metric name, unit in field names).

## Crash record

`kind = 8`. One argument, `B`, holding a complete crash record (magic `CLCR`, CRASH_FORMAT.md).
Writers set `event_id = 0`, module 0 and level 8 EMERGENCY; readers accept any level. Crash
records normally travel outside a capture (emergency store, hex text); this kind exists so one
recovered after reset can be forwarded in-band. Version 0.1.0 has no device-side writer for it
yet; the host tools read it (`clio crash` on a capture).

## Profile record

`kind = 9`. Arguments: `u scope_id, u calls, u inclusive_ticks, u exclusive_ticks,
u max_inclusive_ticks`. Ticks are in the record's clock domain.

## Framing

A frame is `COBS(record || crc32(record) as u32) || 0x00`. CRC-32 is the IEEE 802.3 polynomial,
reflected, init and final xor `0xFFFFFFFF` (zlib `crc32`). A corrupted frame is discarded at the
next `0x00`; the receiver resynchronises without losing later frames. The CRC detects accidental
corruption only; it is not authentication.

## Capture file

`"CLIOCAP1"` (8 bytes) followed by frames. A capture should begin with a session record.
