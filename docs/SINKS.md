# Sinks and the dispatcher

`clio::sinks` (target `clio_sinks`, depends on `clio::core` and `clio::buffer`) moves records
out of a `clio::buffer::mpsc_ring` to their destinations. Headers live in
`src/sinks/include/clio/sinks/`.

## Dispatcher

```cpp
clio::sinks::dispatcher d;
d.init(ring, cfg);          // cfg: clock, loss interval, sequence source, extra loss counters
d.attach(uart_sink);        // up to CLIO_MAX_SINKS sinks
d.drain(64);                // caller-driven: no thread of its own
```

`drain(max_records)` first calls `poll()` on every attached sink, then for each committed record
(at most `max_records`):

1. parses it once with `wire::parse_record`;
2. offers it once to every attached sink, in slot order (`sink::offer`: filter, `consume`,
   statistics);
3. pops it from the ring.

Malformed records are popped and counted in `dispatcher_stats::corrupt`.

### Record ownership

The ring owns the record bytes until the dispatcher pops them. `consume(rec, raw)` gets views
into the ring slot: `raw` and every view inside `rec`, including string arguments, are valid only
for the duration of the call. A sink that keeps anything must copy it before it returns. The
memory and stream sinks copy the framed record into their own staging memory. A callback sink
must do the same.

### Non-blocking contract

`consume`, `poll` and `flush` must never wait. A sink that cannot take a record now reports it
lost (`no_space`, `would_block` or `busy` count as *dropped*; other errors count as *failed*).
So a slow or unavailable destination cannot block the producer, which only writes into the
ring, or any other sink. The test `SlowTransportDoesNotBlockOtherSinksOrProducer` checks this.

### No sink attached

`drain()` still pops. Those records count as `undelivered`, never as delivered. They go into the
loss counter `sink_dropped` (5), and the first sink attached later receives a loss record that
reports them.

### Attach and detach

The sink table has `CLIO_MAX_SINKS` slots. Each slot has one atomic word: the state (free,
claiming, active, in use, releasing) plus an attachment generation, which prevents ABA between a
detach and a re-attach. Before calling into a sink, `drain()` moves its slot from active to
in use with a CAS, and moves it back afterwards.

`detach(s)` (any thread):

| result      | meaning |
|-------------|---------|
| `ok`        | Detached. The dispatcher is not inside the sink and will never call it again, so the sink may be destroyed. |
| `busy`      | `drain()` is inside the sink right now (or kept re-entering it during the bounded retries). Retry later. Calling `detach` from inside the sink's own callback always returns `busy`. |
| `detached`  | The sink was not attached. |

`attach` returns `no_space` when the table is full and `invalid_argument` when the sink is
already attached. The threaded test `DetachRaceNeverCallsDetachedSink` runs a producer, a
draining consumer and an attach/detach churn thread. It passed 40 consecutive runs under
ThreadSanitizer.

### Loss records

After each `drain()` the dispatcher builds a snapshot of the loss counters defined in
`docs/EVENT_FORMAT.md`:

| id | source |
|----|--------|
| 1, 2, 7, 8 | ring statistics (no space, too large, aborted, abandoned) |
| 3, 4 | `dispatcher_config::collect_loss` (for example logger `dropped` / `truncated`) |
| 5 | per-sink `dropped`, accumulated monotonically, plus records popped with no sink attached |
| 6 | per-sink `failed`, accumulated monotonically |

If the snapshot differs from the last one reported, the dispatcher emits a loss record:

- kind 6, event id 0, module 0, level WARNING;
- a time stamp when a clock is configured;
- sequence from `next_sequence` (bind it to `logger::next_sequence` so the record joins the
  logger's stream);
- arguments: `(id, value)` pairs for every counter that is not zero.

The record goes directly to the attached sinks, not through the ring, so it is produced even
while the ring is full. `loss_interval` limits how often a loss record is emitted: in clock ticks
when a clock is configured, otherwise in `drain()` calls. Counters are cumulative and saturating.
A sink that drops the loss record itself raises the counter, so another loss record follows after
the interval.

Context: `drain`, `poll`, `flush` and `emit_loss_now` run from one consumer context. `attach`,
`detach`, `stats` and `loss` may run from any context: they are lock-free and use bounded loops.

## Sink interface

```cpp
class sink {
    virtual status consume(const wire::parsed_record&, bytes_view raw) noexcept = 0;
    virtual status poll() noexcept;   // asynchronous progress
    virtual status flush() noexcept;  // push staged bytes now; would_block if some remain
    void set_min_level(level);        // applies to kinds log, event, text only
    void set_kind_mask(std::uint32_t);// kind_bit(wire::kind::...)
    status offer(rec, raw);           // filter + consume + statistics
    sink_stats stats();               // accepted, filtered, dropped, failed
};
```

Records rejected by a filter count as *filtered*, which is intentional and is not loss.

## Sinks

| sink | behaviour |
|------|-----------|
| `null_sink` | Accepts and discards every record. |
| `callback_sink` | Calls `status fn(ctx, rec, raw)`. The status is classified like `consume`. |
| `memory_sink` | Stores each record as one frame, `COBS(record ‖ crc32) 0x00`, in caller memory. When full it drops the newest record. `read()` returns a byte stream that is a valid capture body (prepend `CLIOCAP1` to make a file). The consumer and one reader context form an SPSC pair. |
| `stream_sink` | Framed records go to an injected transport through a bounded staging queue (below). |
| `text_sink` | Renders a line on the device and passes it to an injected `text_writer`. |

### Stream sink and transports

```cpp
struct transport {
    std::size_t (*write)(void* ctx, const std::uint8_t*, std::size_t) noexcept; // bytes accepted
    bool (*ready)(void* ctx) noexcept;   // optional
    void* ctx;
};
```

- `consume()` encodes a whole frame into the staging queue (caller memory). If the frame does
  not fit, the record is *dropped*. Frames are never split when staged.
- While the link is writable, staged bytes go out in `consume`/`poll`/`flush`, at most
  `max_writes_per_poll` write calls per pump. A partial write consumes exactly the accepted
  bytes. The link then becomes *waiting*, and the sink calls neither `write` nor `ready` again
  until the transport calls `notify_writable()` (from an ISR or a thread, or from inside
  `write`). A transport that cannot notify sets `transport_notifies = false`; `ready()` is then
  checked once per `poll`.
- `notify_disconnected()` stops all writes. Records keep being staged until the queue is full.
  `notify_connected()` resumes. The unsent remainder of a frame that was partly written before
  the disconnect is discarded and counted as dropped, because the peer never saw its beginning.
  For byte streams a `0x00` is sent first so the receiver resynchronises.
- `datagram = true`: the staging queue keeps frames contiguous, and every write carries exactly
  one whole frame.

Notifications only set atomics and are safe from any context.

### Text sink

`format_record` renders `[ticks@dDOMAIN] LEVEL module: message`. The message depends on the
record kind:

- log records: the format string from the dictionary, with `{}` placeholders filled from the
  tagged arguments (`{:x}` for hexadecimal, `{{`/`}}` for literal braces);
- events: `name field=value ...`;
- text records: the text;
- loss records: the counter names.

Without a dictionary entry the event id and the raw arguments are shown. Control characters are
escaped. Output is bounded by the caller's buffer; the newline survives truncation. Floating-point
values are approximate, with at most 6 decimals.

`dictionary::linked()` reads the `clio_dict` section through the weak, hidden
`__start_clio_dict` / `__stop_clio_dict` symbols. If an image has no such section, or the
section is not loaded (the `INFO` placement on targets), the dictionary is empty and rendering
falls back to ids. The test binary `clio_sinks_nodict_tests` checks this case. Lookups are
linear in the number of entries and bounds-checked.

The text writer is called synchronously with one line. It must not print through a stdio stream
that is bridged into Clio: see `COMPATIBILITY.md`.

## Tests

- `src/sinks/tests/`:
  - frame queue model tests (randomised, both storage modes);
  - dispatcher semantics: multi-sink, filters, no sink, loss records with and without a clock,
    corrupt records, table rules, detach from inside a callback, slow sink, threaded detach race;
  - stream sink: random partial writes checked against an independent framing receiver,
    backpressure without polling, full staging, disconnect mid-frame and reconnect, start
    disconnected, `ready()` handling, datagram mode across wrap;
  - memory sink;
  - text formatting and the dictionary.
- `clio_sinks_nodict_tests`: image without a dictionary.
