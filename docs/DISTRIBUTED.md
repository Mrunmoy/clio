# Distributed tracing (`clio::distributed`)

Targets:

- `clio_distributed` (`clio::distributed`): trace / span / session identities, W3C Trace Context
  `traceparent` and `tracestate`, propagation through an injected carrier, clock-domain comparison.
  Depends only on `clio::core`; no HTTP, TCP, TLS or any transport.
- `clio_distributed_export` (`clio::distributed_export`): distributed span Trace records (op 40)
  through a logger, and the `CLIO_DISTRIBUTED_SPAN` macro (`<clio/distributed.hpp>`). Optional.

## Identities

- `trace_id` (16 bytes) and `span_id` (8 bytes); all-zero is invalid.
- Generated only through an injected `random_source` (`fill(ctx, dst, n)`). Clio ships no default
  generator and makes no claim about the quality of the one supplied; use a hardware TRNG, a DRBG
  seeded from one, or `getrandom()` on a host. A source that returns all-zero bytes four times in a
  row yields `corrupt`; without a source the result is `unsupported`.
- `start_root(rng, sampled, ctx)`: new trace id and span id, no parent.
  `start_child(rng, parent, ctx)`: same trace and flags, new span id (different from the parent's),
  `ctx.parent = parent.span`. The parent may be local or remote (extracted).
- `session_identity`: caller-defined device id bytes (up to 16), a boot id from a counter the
  caller persists, and a random 64-bit session id per boot.

## W3C Trace Context

Implemented against the W3C Recommendation (version 00 of `traceparent`). Tests are named after
the sections they check (`src/distributed/tests/test_w3c_conformance.cpp`,
`test_tracestate.cpp`, `test_propagation.cpp`).

`parse_traceparent()` rejects the header (caller restarts the trace and drops tracestate, 4.3)
when:

- the version is not two lowercase hex digits followed by `-`, or is `ff` (3.2.2.1, 3.2.4);
- version 00 is not exactly 55 characters `00-<32 hex>-<16 hex>-<2 hex>`, uses uppercase or other
  characters (3.2.2), or has an all-zero trace-id (3.2.2.3) or parent-id (3.2.2.4);
- a higher version is shorter than 55 characters, its 00 fields are not valid, or the character
  after the flags is neither `-` nor the end (3.2.4). Later fields are not interpreted.

Only the `sampled` flag is interpreted; other flag bits are ignored on input and written as 0
(3.2.2.5.2, 4.3). `format_traceparent()` always writes version 00 with parent-id = the current
span id (3.4). A randomized test compares 20 000 mutated headers against an independent
regular-expression validator built from the ABNF.

`tracestate` keeps up to 32 members (3.3.1.2) in `CLIO_TRACESTATE_MAX_BYTES` (default 512) bytes of
fixed storage:

- keys: simple keys and multi-tenant `tenant@system` keys with the 3.3.1.3.1 character sets and
  lengths; values: 1..256 printable characters without `,` and `=`, not ending in a space
  (3.3.1.3.2);
- optional whitespace and empty members are accepted (3.3.1.1); several header fields are joined
  in order (`parse(fields, n)`, 3.3.1.1); duplicate keys make the header invalid (3.3.1.4); an
  invalid header is discarded as a whole (allowed by 4.3);
- `set()` adds or updates a member and moves it to the front, `erase()` deletes; other members
  keep their order (3.5);
- when storage or the output limit is exceeded, whole members are removed: those longer than 128
  characters first, then from the end (3.3.1.5). `format(out, cap, limit)` applies the same rule.

## Propagation

```cpp
struct carrier {
    status (*set)(void* ctx, std::string_view key, std::string_view value) noexcept;
    status (*get)(void* ctx, std::string_view key, char* dst, std::size_t cap,
                  std::size_t& len) noexcept;
    void* ctx;
};
```

`inject(carrier, ctx, &tracestate)` writes `traceparent` (and a non-empty `tracestate`) with
lowercase keys. `extract(carrier, ctx, &tracestate)` returns `ok` with the remote parent context,
`not_found` without traceparent (tracestate discarded, 4.2) or `invalid_argument` for an invalid
traceparent (tracestate discarded, 4.3); an invalid tracestate never affects traceparent (3.3).
The carrier maps keys to whatever the transport has: HTTP headers (match names
case-insensitively, 3.2.1), CoAP/MQTT options or properties, or fields in a UART / USB / IPC frame
(the tests include a `key:value` line protocol).

## Span records

`emit_span(logger, site, ctx)` / `CLIO_DISTRIBUTED_SPAN("name", ctx)` emit a Trace record with
`u 40, B trace_id(16), u span_id, u parent_span_id, u flags`. Span ids are the big-endian values of
the 8 id bytes (so their hex form equals the W3C text), a root has parent 0, and unknown flags are
not exported. The macro uses `clio::log::installed()`, follows `CLIO_ENABLE_DISTRIBUTED_TRACING`
and the module's tracing flag, and does not evaluate its context argument when compiled out.

## Clock domains and ordering across devices

`to_estimate(domain, clock_key, ticks, out)` converts ticks to nanoseconds on the domain's scale
(realtime_unix ticks are already nanoseconds; other kinds are scaled by `frequency_hz`), and
carries `sync_state` and the uncertainty bound. `effective_uncertainty()` is the domain's bound
when it is synchronised or in holdover and "unknown" otherwise.

`compare(a, b)` returns `before`, `after` or `concurrent_unknown`:

- same clock (same `clock_key` and domain id): direct comparison; equal times are
  `concurrent_unknown`;
- otherwise both must be `realtime_unix`, synchronised or in holdover, with known uncertainty,
  and their intervals `[t - u, t + u]` must be disjoint (touching intervals are not ordered).
  Everything else is `concurrent_unknown`.

A randomized test checks soundness: when every measurement lies within its stated uncertainty of
the true time, `compare` never contradicts the true order. Clio never claims a cross-device order
when the uncertainty intervals overlap or are unknown.

## Limits

- `extract()` uses about 2 x `CLIO_TRACESTATE_MAX_BYTES` + 0.3 KiB of stack; a tracestate longer
  than 2 x `CLIO_TRACESTATE_MAX_BYTES` on the wire is dropped as a whole, and traceparent values
  longer than 256 characters (future versions) are rejected.
- Trace Context Level 2 (the `random` trace flag) is not implemented: bit 1 is cleared on output
  like any unknown flag.
