# Clio host tools

`clio` is the host-side companion of the device library: it extracts the event dictionary from a
firmware ELF, decodes captures and live serial streams, decodes crash records, and exports traces
and metrics. The package lives in `host/` (`clio_tools`, Python >= 3.10).

```
pip install ./host                # core: standard library only
pip install './host[serial]'      # + pyserial for `clio monitor`
pip install './host[test]'        # pytest, hypothesis, perfetto, pyelftools, opentelemetry-proto
python -m clio_tools --help       # without installing
```

Core decoding (wire format, ELF reader, dictionary, crash records, exporters) uses only the
standard library. Optional packages are imported only by the feature that needs them: `pyserial`
(`monitor`), `opentelemetry-proto` + `protobuf` (OTLP validation; a hand-checked structure check is
used and reported when absent). `perfetto`, `pyelftools` and `babeltrace2` are used by the tests
only, as independent validators.

The wire decoder (`clio_tools/wire.py`) was written from `docs/EVENT_FORMAT.md` alone, without
reading `src/core/wire.cpp`, so that host and device are two independent models of the format.
`host/tests/test_cpp_interop.py` builds a small program against the C++ logger and checks that
both models agree, and that the C++ crash `record_writer` output parses (and that
records from the host encoder pass the device's `crash::validate`).

## Exit codes

`0` success; `1` error (bad input, unreadable file, build-id mismatch, missing tool, ...; the
message on stderr starts with `clio <command>: error:`); `3` with `--strict` when the input was
decoded but had problems (corrupted frames, sequence gaps, signature mismatches, unreconciled loss).

## `clio dict <firmware.elf> [-o firmware.events.json]`

Reads the `clio_dict` section (ELF32/ELF64, either byte order; own section reader), scans for
`CLD1` entries, and:

- verifies every module id and event id by recomputing FNV-1a (`--no-verify` to skip);
- merges identical identities (same kind, level, module, text, signature) and keeps every
  source location;
- fails on an identity **collision** (same event id, different identity inputs), naming both sites;
- records the GNU build-id note (`.note.gnu.build-id`) when present.

Errors: not an ELF, truncated ELF header or tables, no `clio_dict` section, `NOBITS` section,
section or entry extending past the file/section ("truncated"), malformed entries.

Dictionary JSON (`format: "clio-dictionary"`, `version: 1`): `build_id` (hex or null), `machine`,
and `entries[]` with `id`, `kind`, `level`, `module`, `module_id`, `text`, `signature`, `fields`,
`locations[] {file, line}`.

## `clio decode capture.bin [--dictionary d.json] [--elf fw.elf] [--format text|json]`

Input is a `CLIOCAP1` capture or a raw framed stream (detected by the magic). Frames are
`COBS(record || crc32) 0x00`; a bad frame is discarded and decoding resynchronises at the next
`0x00`. Records are validated strictly (kind, `body_len`, optional fields inside the body, every
argument tag and length, ULEB128 <= 10 bytes and <= 2^64-1, bool 0/1); trailing bytes after the
last argument are reported per record.

- Log/text records: `{}`, `{:x}`, `{:X}`, `{:#x}` and `{:#X}` placeholders are substituted in
  order (matching `src/sinks/text_format.cpp`); `{{` / `}}` are literal braces (the C++ fixture
  confirms the device stores the format string unchanged; the spec does not define escaping). The
  argument type signature is compared with the dictionary first; on a mismatch the raw arguments
  are shown with the mismatch instead of a misleading rendering. A truncated record may carry a
  prefix of the signature; missing arguments render as `<missing>` and are labelled.
- Events render as `name field=value ...`; trace, metric, profile, loss and session records are
  rendered with their per-spec argument names; unknown event ids are reported.
- Session records: build id compared with the dictionary (and `--elf`); a mismatch is an error
  unless `--allow-mismatch`.
- Sequence gaps per session with a bounded reorder window (`--reorder-window`, default 64): a
  hole is declared missing only after `window` later records have arrived; late arrivals shrink
  the gap and are counted; duplicates are counted; sequence numbers are unwrapped modulo 2^32.
- Timestamps are converted only with the session's clock-domain metadata: `frequency_hz` gives
  seconds since the domain's epoch (`1.234567000s@d0`); `realtime_unix` domains (nanosecond ticks
  since 1970) print as UTC with the sync state when not synchronised. Without a session record or
  a frequency, raw ticks are shown (`ticks=N@dD`). Counters narrower than 64 bits are extended
  across rollovers (a backwards step of more than half the range); smaller backwards steps are
  reported as non-monotonic and never "corrected".

## `clio crash input --elf fw.elf [--toolchain-prefix arm-none-eabi-] [--format text|json]`

Input may be a file of binary crash records (`CLCR`, base layout shared with the crash module),
a Clio capture carrying crash records as a `B` argument of a kind-8 record, or a text log with
Elysium-style dumps between `=== CRASH DUMP BEGIN ===` and `=== CRASH DUMP END ===` (markers
matched as substrings, `\r\n` tolerated, an unterminated dump is still shown and flagged).

- Independent decoders: CFSR (MMFSR/BFSR/UFSR), HFSR, MMFAR/BFAR validity (MMARVALID/BFARVALID),
  EXC_RETURN (ARMv7-M ARM B3.2.15-B3.2.18), and ARMv7-A short-descriptor DFSR/IFSR (FS[4:0],
  WnR, ExT, CM, domain; LPAE format flagged, not decoded). For text dumps the device's own
  "Decoded:" lines are shown separately from Clio's decode.
- Symbolication with `<prefix>addr2line -fiaC` (inline frames shown innermost first) or
  `llvm-symbolizer` (`--symbolizer`). The Thumb bit is cleared before lookup. PC is labelled as the
  faulting instruction, except for imprecise bus faults. LR is looked up as the return address,
  and `LR-1` as the call site, explicitly labelled **HEURISTIC**. An `EXC_RETURN` value in LR is
  not looked up.
- Stack snapshots: words that fall into executable `PT_LOAD` segments (odd values only on
  M-profile) are listed under **"Candidate return addresses from stack snapshot (unverified)"**.
  They are never presented as a call stack.
- `--format json` emits machine-readable JSON (`{"crashes": [...], "errors": [...]}`) with parsed
  metadata, registers, decoded fault status lines, symbolicated lookups, and stack candidates.
- Errors: ELF architecture differs from the record's (`e_machine`), build id differs
  (`--allow-mismatch` to override), no symbolizer found, malformed/truncated/CRC-failing records.

## `clio monitor --port /dev/ttyUSB0 [--elf fw.elf] [--dictionary d.json]`

Serial monitor (pyserial). Frames end at `0x00`, text lines at `\n`: a printable line is shown
as soon as its newline arrives; other bytes wait for the next delimiter and are decoded as a
frame (text in front of a frame is split off). Elysium crash dumps are detected in the text and
decoded/symbolicated when the dump ends. Disconnects and open failures are retried
(Elysium `crash_monitor.py` behaviour); a missing addr2line only disables symbolication. Lines are
prefixed with the **host receive time** (`--no-host-time` to disable); device time comes only
from records.

## `clio trace capture.bin -d d.json --format chrome|perfetto|ctf -o out`

One clock domain is exported (`--domain`, default: the domain of the first trace record);
records without a timestamp or in another domain are skipped and counted in the output metadata.

Chrome Trace Event JSON (`chrome`/`perfetto`): `pid` = core, `tid` = context id; IRQs on
`IRQ n` threads, task scheduling on a per-core `core N scheduler` thread. Spans (op 1/2) become
`X` events with their exact duration; IRQ enter/exit `B`/`E`; task switch in/out `X`; async
(op 5/6) and DMA submit/complete `b`/`e`; trace counters and scalar metrics `C`; instants and all
other ops `i` with their named arguments; log/event records `i` (`--no-logs` to omit). An
incomplete span or task slice is emitted as `B` without `E` and with
`args["clio.incomplete"] = true` (Perfetto shows it as "did not end", `dur = -1`): no end time is
invented. Ends without a begin are emitted as marked instants. `ts` is microseconds when the
session gives a frequency; otherwise it is raw ticks and `otherData.time_base` says so.

CTF 1.8 (`ctf`): directory with a TSDL `metadata` file and one binary stream file per core
(packet header with magic/uuid, packet context with timestamps, sizes and `cpu_id`). Event
classes: `clio:log`, `clio:metric`, `clio:profile`, `clio:other`, and one `clio:<op>` class per
trace op with typed fields from the spec. The CTF clock uses the session frequency; when unknown,
`freq = 1000000000` and the clock description and stderr state that values are raw ticks.

## `clio metrics capture.bin -d d.json [--format text|json|csv|otlp-json]`

Per metric: samples, last/min/max (counter, up-down, gauge, high-water), min/max/count (min-max),
histogram buckets of the latest snapshot. Percentiles (p50/p90/p99) are **estimates** by linear
interpolation inside a bucket; the first bucket only gives an upper bound and the overflow bucket
only a lower bound, and both are labelled as such. Histogram consistency (bounds increasing, last
bound `INT64_MAX`, bucket counts summing to the count) is checked.

OTLP/JSON follows the opentelemetry-proto JSON mapping (`ExportMetricsServiceRequest`): counter
-> monotonic cumulative `sum`, up-down -> non-monotonic `sum`, gauge/high-water -> `gauge`,
min-max -> two gauge points with `clio.stat`, histogram -> `histogram` with `explicitBounds`
(overflow bound removed). `timeUnixNano` is set only from a `realtime_unix` domain; otherwise it is
omitted and the raw ticks and domain are attached as attributes. Every export is validated with
`google.protobuf.json_format` against the opentelemetry-proto messages when installed (stderr says
which validation ran).

## `clio analyse capture.bin [-d d.json] [--format text|json]`

Counts per kind, level and module; frame statistics (CRC/COBS/malformed, incomplete tail);
unknown ids, signature mismatches, truncated records; sequence gaps, duplicates, late arrivals and
maximum reorder distance; loss counters vs. observed gaps; incomplete spans and ends without
begin; timestamp anomalies (rollovers for `counter_bits < 64`, non-monotonic steps per
(session, domain, core), values wider than `counter_bits`).

Loss reconciliation: loss counters are cumulative and saturating, so the latest value per session
is used. The spec does not say whether ring drops (counters 1, 2) are also counted as logger drops
(3), so two bases are evaluated: logger (3, 5, 6, 7, 8) and ring (1, 2, 5, 6, 7, 8); the report
states which matched, or that neither did. A saturated counter makes the reported loss a lower
bound.

## `clio flight <image> [--dict d.json] [--format text|json] [-o out] [--strict]`

Parses and inspects a raw flight-recorder retained-RAM binary image (layout in
`src/flight_recorder/`).

- Dual-header A/B inspection: validates both 96-byte header copies (magic `CLFR`, version,
  `copy_size`, capacity bounds, build-id length, policy, and CRC-32). If copy A is invalid and
  copy B is valid, decodes from copy B and flags the header as repaired.
- Control block: reports frozen state, freeze cause, trigger reason/sequence/code, in-flight
  reservations, head offset, and saturating committed/dropped/failed-commit counters.
- Record scan: scans every 4-byte offset of the data area, verifies nonce-seeded record CRCs,
  distinguishes committed records from uncommitted (`reserved`/`aborted`) and corrupt headers,
  sorts committed records oldest-first by 32-bit serial sequence number, and decodes Clio wire
  payloads against `--dict`/`--dictionary` (falling back to hex for opaque payloads).
- With `--strict`, exits `3` if the header required backup repair or if any uncommitted/corrupt
  records were found.

## `clio journal <image> --erase-size N [--program-size P] [--dict d.json] [--format text|json] [--export-capture out.cap]`

Parses and inspects a raw persistent flash journal binary image (layout in `src/journal/`).

- Block headers (`CLJB`): validates header version, size, `journal_id`, geometry (`erase_size`,
  `program_size`), and CRC-32; classifies each erase block as `valid` (active chain or stale),
  `erased`, `foreign`, or `corrupt`. If `--program-size` or `--journal-id` is omitted, it is
  inferred from the newest valid block.
- Record walk & torn-write detection: walks the active block chain oldest-to-newest, verifying
  record headers (`CLJR`, journal-id-seeded header CRC), payload CRCs, and trailing commit markers
  (`CLJC` + bitwise-inverted header CRC). Detects torn record headers, torn payloads/missing commit
  markers, non-erased tails after clean boundaries, and sequence gaps.
- `--export-capture out.cap`: writes a `CLIOCAP1` capture file containing COBS-framed committed
  records in oldest-to-newest order (compatible with `clio decode`, `clio trace`, `clio analyse`).
- With `--strict`, exits `3` if torn writes, sequence gaps, or corrupt blocks were detected.

## Testing and fuzzing

```
cd host && python -m pytest -q          # unit, CLI, property (hypothesis) and interop tests
cd fuzz/host && python make_seeds.py    # regenerate the seed corpus
python fuzz_frame.py  /tmp/work corpus/frame  -max_total_time=120
python fuzz_record.py /tmp/work corpus/record -max_total_time=120
python fuzz_crash.py  /tmp/work corpus/crash  -max_total_time=120
python fuzz_dict.py   /tmp/work corpus/dict   -max_total_time=120
```

Independent validators used by the tests: Perfetto `TraceProcessor` loads the Chrome JSON and the
tests query slice names, timestamps, durations, depths, counters and thread names; `babeltrace2`
reads the CTF directory and the tests check event counts and field values; protobuf `json_format`
parses the OTLP output; `pyelftools` and binutils `readelf` cross-check the ELF reader and build
id; `arm-none-eabi-gcc`/`addr2line`/`llvm-symbolizer` produce real symbolication.

## Known limitations and spec questions

- The record header has no logger/stream id, so gap detection is per session; captures that mix
  several loggers in one session would show spurious gaps.
- The payload of kind-8 (crash) records is not specified in `EVENT_FORMAT.md`; the tools accept a
  `B` argument containing a `CLCR` record.
- Placeholder escaping (`{{`, `}}`) is not specified; fmt-style escaping is assumed.
- The semantic difference between counter (cumulative snapshot vs. delta) is not specified; values
  are treated as cumulative snapshots.
- `docs/CRASH_FORMAT.md` did not exist when the crash decoder was written; it follows the shared
  base layout and the ids in `src/crash/include/clio/crash/record.hpp` (x86_64 DWARF register
  numbers, POSIX `signo`/`si_code`/`errno`/`trapno`/`error_code` status ids, `si_addr` address
  source). Host-simulation (arch 7) register ids are shown as `regN`. Signal names assume Linux
  numbering and say so.
