# Flight recorder

`clio::flight_recorder` (target `clio_flight_recorder`, depends on `clio::core` only) keeps the
most recent Clio records in a bounded circular region of RAM so that the moments before a fault,
watchdog reset or application trigger can be inspected afterwards. The region is self-describing:
a raw dump of it can be decoded on the host, and a region that survived a reset is recovered by
`attach()`.

Header: `src/flight_recorder/include/clio/flight_recorder/recorder.hpp`.
Linker example: `src/flight_recorder/linker/clio_retained.ld`.

## Model

- Records are opaque byte strings, normally Clio records (`docs/EVENT_FORMAT.md`). The recorder
  never interprets them, with one exception: `append(bytes)` reads byte 2 (level) of a record whose
  byte 0 is a valid kind (1..9) and that is at least 16 bytes long, for the severity trigger.
  `append(bytes, level)` takes the level explicitly.
- Memory is caller-owned: a static array, or a `NOLOAD` linker section so that startup code does
  not clear it. Nothing is allocated.
- Overflow policy, fixed at `format()`:
  - `overwrite_oldest` (default): a new record goes at the write offset if it fits before the end
    of the data area; otherwise it wraps to offset 0 once no reservation from the current lap is
    still in flight (`in_flight == 0`). If another producer is mid-write when the write offset
    reaches the end of the data area, the wrapping reservation is rejected with `status::busy` and
    counted in `dropped`, never overwriting an in-flight record. Every older committed record whose
    bytes a new reservation overlaps is lost. Bytes skipped at the end are not written, so an old
    record there stays readable until it is overlapped (it is older history, still genuine).
  - `drop_newest`: once a record does not fit before the end, it is rejected and counted; the
    oldest history is kept until `clear()`.

## Lifecycle

| Call | Effect |
|------|--------|
| `format(region, cfg)` | Destroys the region and starts recording. |
| `attach(region)` | Validates an existing region; never reinterprets unknown contents. |
| `append` / `reserve`+`write`+`commit` | Producers. |
| `trigger(code)`, severity trigger | Start the post-trigger window. |
| `freeze()`, `freeze_from_fault(code)` | Stop new reservations. |
| `snapshot(dst)` | Copy a frozen region for export. |
| `clear(boot_id)` | Discard records and record again with the stored configuration. |

`attach()` results:

| Region contents | Result | Region modified? |
|-----------------|--------|------------------|
| No header magic in either copy | `status::not_formatted` | No |
| Magic present, both copies fail CRC or validation | `status::corrupt` | No |
| Primary copy invalid, backup valid | `ok`, `header_repaired = true` | Primary rewritten from backup |
| Valid and frozen | `ok`, `was_frozen = true` | In-flight count cleared |
| Valid and still recording (reset without freeze) | `ok`, frozen with reason `recovered` | Frozen, in-flight count cleared |

After a successful attach the recorder is frozen; export the previous boot's records (for
example into the journal) and call `clear()` to record again. Starting from unknown or corrupt
memory is an explicit decision: the application calls `format()`.

## Region layout (normative)

All integers little-endian. Offsets are bytes from the start of the region. The region must be
8-byte aligned. Region size = 240 + capacity; capacity is a multiple of 4, at least 20 and at most
(2^24 - 1) * 4 bytes.

| Offset | Size | Content |
|--------|------|---------|
| 0      | 96   | Header copy A (primary) |
| 96     | 96   | Header copy B (backup, identical) |
| 192    | 48   | Control block |
| 240    | capacity | Data area |

### Header copy (96 bytes, written only by `format()`/`clear()`, protected by CRC)

| Offset | Size | Field |
|--------|------|-------|
| 0  | 4  | magic `0x52464C43` (bytes `C L F R`) |
| 4  | 2  | layout version = 1 |
| 6  | 2  | header copy size = 96 |
| 8  | 4  | capacity (data area bytes) |
| 12 | 4  | nonce: seed of every record CRC (changes on every format/clear) |
| 16 | 8  | boot id |
| 24 | 1  | policy: 0 overwrite oldest, 1 drop newest |
| 25 | 1  | severity trigger level (0..8, 9 = off) |
| 26 | 1  | build id length (0..32) |
| 27 | 1  | reserved, 0 |
| 28 | 32 | build id bytes, zero padded |
| 60 | 1  | clock domain id |
| 61 | 1  | clock kind (`clio::clock_kind`) |
| 62 | 1  | sync state (`clio::sync_state`) |
| 63 | 1  | counter bits |
| 64 | 8  | clock frequency Hz (0 = unknown) |
| 72 | 4  | clock uncertainty ns (0xFFFFFFFF = unknown) |
| 76 | 4  | post-trigger record count |
| 80 | 12 | reserved, 0 |
| 92 | 4  | CRC-32 (IEEE, zlib) of bytes 0..91 |

A copy is valid if magic, version, size and CRC match and capacity, build id length and policy
are in range. Copy A is used if valid, else copy B.

### Control block (offset 192, updated in place, not CRC protected)

Each field is a 32-bit word updated with atomic operations (native little-endian 32-bit stores;
the code refuses to compile on big-endian targets). The decoder treats these as hints: record
recovery never depends on them.

| Offset | Field |
|--------|-------|
| 192 | head word: bit 31 frozen, bits 24..30 open reservations, bits 0..23 write offset / 4 |
| 196 | next sequence number |
| 200 | committed records since format (saturating) |
| 204 | dropped records: frozen, no space, too large, contention (saturating) |
| 208 | failed commits: frozen before commit, overwritten before commit, aborted (saturating) |
| 212 | trigger word: bits 0..7 first trigger reason, bits 8..15 trigger level, bits 16..23 freeze cause |
| 216 | trigger sequence (sequence of the triggering record, or next sequence at the trigger) |
| 220 | trigger code (application code, fault code) |
| 224 | post-trigger records remaining |
| 228 | trigger requests seen (including ignored repeats) |
| 232 | next sequence observed by the freezer |
| 236 | reserved |

Reasons: 0 none, 1 severity, 2 application, 3 fault, 4 recovered after reset, 5 manual.

### Record (at a 4-byte aligned offset inside the data area)

| Offset | Size | Field |
|--------|------|-------|
| 0  | 4 | word0: bits 0..7 state, bits 8..31 = sequence bits 0..23 |
| 4  | 4 | sequence |
| 8  | 4 | payload length L (> 0) |
| 12 | 4 | CRC-32 of bytes 4..11 followed by the payload, seeded with the header nonce |
| 16 | L | payload |

The next record starts at `align4(16 + L)` from this one. States: `0x52` reserved, `0x43`
committed, `0x41` aborted. "Seeded" means `zlib.crc32(data, nonce)` chaining semantics.

A record is **valid** iff state is committed, word0's sequence bits equal the low 24 bits of the
sequence field, `L` fits in the data area after the header, and the CRC matches. Seeding with the
nonce means record images from another region instance or from before a `clear()` never validate.

## Decoding and recovery

`parse_region()` + `scan_records()` (usable on the device or on the host, on a live frozen region
or on a snapshot) scan **every 4-byte offset** of the data area:

1. At offset `o`, if the bytes form a valid record, emit it and continue at `o + align4(16+L)`;
   bytes inside a valid record are never examined as headers.
2. Otherwise count it (corrupt if state committed but CRC wrong; uncommitted if reserved/aborted
   with a consistent header) and continue at `o + 4`.
3. Sort the emitted records by sequence using serial-number arithmetic relative to the newest.

The scan is bounded (capacity / 4 iterations, CRC only on plausible committed headers) and does
not use the stored write position, so a stale or scribbled control block does not lose records.
A corrupt record costs only that record. A partially overwritten old record fails its CRC and is
dropped.

Accounting: with no corruption, `committed - records found` is exactly the number of committed
records lost to overwriting (verified against a reference model, see Tests).

## Concurrency, freeze and triggers

- Reservation: one compare-and-swap on the head word (offset, open-reservation count, frozen
  bit). At most 32 retries, then `status::busy` (counted as dropped); on one core retries are
  bounded by interrupt nesting. Within a lap, reservations occupy strictly disjoint byte ranges.
  In `overwrite_oldest` mode, wrapping back to offset 0 requires `in_flight == 0`; if another
  reservation is still open at the end of a lap, the wrapping reservation returns `status::busy`
  (counted in `dropped`) rather than lapping an active writer. Because every producer releases the
  head word (`acq_rel` decrement of `in_flight`) after finishing its writes, the wrapping CAS
  observing `in_flight == 0` establishes a formal C++20 release-acquire happens-before edge from
  every prior producer to the new lap. No bytes in the data area are ever overwritten concurrently
  (verified with ThreadSanitizer with zero suppressions). The sequence number is taken with a
  fetch-add after the reservation, so with preemption sequence order can differ from position
  order; the decoder orders by sequence.
- The producer then writes word0 = reserved (invalidating any old header at that offset), the
  sequence and length, copies the payload, and computes the CRC **from the caller's bytes**.
- Commit: writes the CRC, checks the frozen bit, transitions word0 from reserved to committed with
  one CAS, increments `committed`, and then decrements `in_flight` with one `acq_rel` fetch-add.
  If the region froze before the check, the commit fails (`status::disabled`), `in_flight` is
  decremented, and the record stays reserved.
- `freeze()`: one fetch-or of the frozen bit. Reservations after it fail. A reservation open at
  that moment can never commit, so it is excluded from the image. A commit that passed its
  freeze check before the freeze completes with a single CAS; on a single core where the freezer
  preempted exactly between the two steps and the producer never resumes (fault, reset), that
  record appears reserved and is excluded. The decoder never returns a record whose bytes were
  not fully written and CRC-sealed.
- `snapshot()`: requires `frozen && in_flight == 0` (checked via an `acquire` load of the head
  word), copies the immutable headers, reads the control block words atomically (so late
  post-freeze counter updates cannot race with snapshot), and copies the immutable data area.
- Fault handler: `freeze_from_fault(code)` is lock-free, bounded (one fetch-or, a few stores, one
  CAS on the trigger word) and does not wait for any other context. It freezes immediately, even
  inside a post-trigger window.
- Triggers: the first trigger (severity record at or above `trigger_level`, `trigger(code)`, or a
  freeze without a prior trigger) records reason, level, sequence and code. With
  `post_trigger_records = N`, recording continues for N more committed records and then freezes
  (cause = the trigger reason); N = 0 freezes immediately. Pre-trigger history is whatever the
  ring holds. Repeated triggers are counted (`triggers`) and otherwise ignored: they do not move
  the trigger point or extend the window. Triggers after the freeze return `disabled`.
- ARMv6-M (no CAS): pass a `clio::critical_section` in `config::cs` (and to `attach`). The head and
  record-word updates then run inside it (a load and a store, constant time); copying and CRC
  never do. Build with `CLIO_FLIGHT_RECORDER_CS_ONLY=1` to compile the CAS path out (then a
  critical section is mandatory); this leaves no `__atomic_*` library calls
  (checked with `arm-none-eabi-g++ -mcpu=cortex-m0plus`).

## Which resets preserve RAM

Nothing below was verified on hardware for this project. It summarises vendor documentation and
common practice; confirm on the target before relying on it. **RAM does not survive power loss.**
A battery or supercapacitor backed domain keeps its contents only while that supply holds.

### Cortex-M (STM32F4, STM32H7)

| Reset | SRAM contents | Notes |
|-------|---------------|-------|
| Software reset (`SYSRESETREQ`) | Not cleared by the reset itself | Startup code clears `.bss`/initialises `.data`: the region must be `NOLOAD` and outside them. |
| Independent / window watchdog | Not cleared by the reset itself | Same as above. The main reason to keep a recorder. |
| NRST pin | Not cleared by the reset itself | |
| Brown-out, power-on | Undefined | Treated as lost; `attach()` reports `not_formatted`/`corrupt` or finds no valid records. |
| Standby / shutdown modes | Main SRAM lost | Backup SRAM (4 KiB, F4 and H7) is kept while VBAT/backup regulator is powered. |
| Debugger-initiated reset | Usually not cleared | Debug probes may download images into RAM. |

Further cautions: bootloaders may use RAM; STM32H7 SRAM has ECC, and ECC behaviour after a reset
with a write in flight is not characterised here; some STM32 families (not F4) have an option to
erase SRAM2 on reset. Caches (H7 D-cache) must not hold dirty lines of the region when a fault
handler freezes it: place the region in non-cacheable memory or clean the cache in the fault path.

### Zynq-7000 (Cortex-A9)

| Memory | Behaviour on PS system / watchdog reset | Notes |
|--------|------------------------------------------|-------|
| OCM (256 KiB) | BootROM and FSBL run again and use OCM | Only an OCM range that the BootROM and FSBL provably do not touch could hold a region; not verified. |
| DDR | DDR controller is reset; refresh stops | Contents decay; treat as unreliable unless a board-specific self-refresh scheme is validated. |
| SLCR `REBOOT_STATUS` | Documented to survive non-POR resets | Small: can carry a "region frozen" flag, not records. |

On Zynq the recommended path is to freeze the recorder in the fault handler and persist it with
the journal (QSPI / SD) before resetting, or after reboot if RAM is shown to survive on the board.

## Linker placement

`src/flight_recorder/linker/clio_retained.ld` defines a `NOLOAD`, 8-byte aligned
`.clio_retained` output section in a `RETAINED` memory region. Linked with
`arm-none-eabi-g++ -mcpu=cortex-m4` against a test script: the output section is `ALLOC` only (no
`LOAD`/`CONTENTS`), so startup code neither copies nor zeroes it. Not run on hardware.

## Tests

`src/flight_recorder/tests/` (GoogleTest, `clio_flight_recorder_tests`):

- Layout: header and record bytes checked at the documented offsets with an independent bitwise
  CRC-32.
- Reference model: a deque of committed records with physical placement intervals; a record is
  removed when a later reservation overlaps it. Random operations (appends of 1..capacity/3
  bytes, interrupted reservations later committed or aborted) with fixed seeds, for both
  policies; decoded records, `committed`, `dropped`, `failed_commits` and the overwrite count
  must match the model exactly.
- Wraparound with variable-size records; triggers (severity window, repeated triggers, fault
  inside a window, application trigger, manual freeze); snapshot; critical-section policy.
- Recovery: simulated reset (bytes copied into a fresh buffer and re-attached) while recording
  and while frozen; corrupt primary header (repaired from backup); both headers corrupt (reported,
  untouched); unknown contents (not formatted, untouched); scribbled control block; corrupted
  record payload and length; interrupted producers excluded; stale records after `clear()`.
- Threads: four producers with a freeze at several points, lock-free and critical-section
  policies: the frozen image holds exactly the records whose `append` returned ok, nothing torn,
  no duplicates; heavy overwrite contention never yields a torn or unknown record.
