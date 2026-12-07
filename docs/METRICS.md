# Metrics (`clio::metrics`)

Two targets:

- `clio_metrics` (`clio::metrics`): registry, handles, snapshots, rate and delta helpers. Depends
  only on `clio::core`. An application can register metrics, update them and read snapshots
  without any logging, ring or sink.
- `clio_metrics_export` (`clio::metrics_export`): turns snapshots into Metric records
  (`docs/EVENT_FORMAT.md`, kind 5) through `clio::log::logger::emit_raw`. Optional.

Headers: `<clio/metrics/registry.hpp>`, `<clio/metrics.hpp>` (declaration and update macros),
`<clio/metrics/export.hpp>`.

## Types

| type | handle | update | record arguments after `u metric_type` |
|---|---|---|---|
| 1 counter (monotonic) | `counter` | `add(n)`, `inc()` | `i value, u flags` |
| 2 up/down counter | `up_down_counter` | `add(d)`, `inc()`, `dec()` | `i value, u flags` |
| 3 gauge | `gauge` | `set(v)` | `i value, u flags` |
| 4 histogram | `histogram` | `record(v)` | `u count, i sum, u bucket_count, (i bound, u count)...` |
| 5 min/max | `min_max` | `record(v)` | `i min, i max, u count` |
| 6 high-water mark | `high_water` | `record(v)` | `i value, u flags` |

Flags bit0 = saturated. A min/max with no samples reports `0, 0, 0`; a high-water mark with no
samples reports 0.

## Registry and storage

```cpp
clio::metrics::metric_slot slots[16];          // caller-owned
clio::metrics::registry reg;
reg.init(slots, 16);

CLIO_METRIC_COUNTER(rx_packets, "rx_packets", "packets");
static constexpr std::int64_t k_bounds[] = {100, 500, 1000, 5000};   // microseconds
CLIO_METRIC_HISTOGRAM(rx_latency, "rx_latency", "us", k_bounds);
clio::metrics::histogram_storage<4> lat_buckets;                       // caller-owned buckets

clio::metrics::counter rx;
clio::metrics::histogram lat;
reg.add(rx_packets, rx);
reg.add(rx_latency, lat, lat_buckets.buckets, 5);
rx.inc();
lat.record(740);

clio::metrics::metric_snapshot s;
reg.snapshot(0, s);
```

`registry::add()` returns `ok` (also when the same identity with the same type is registered
again: the handle binds to the existing slot), `disabled` for a compiled-out descriptor (handle
stays inert; updates are no-ops), `invalid_argument` (type/handle mismatch, malformed bounds or
labels, identity collision with a different type), or `no_space` (registry full, cardinality cap).
Rejections are counted in `registry::stats()`. Strings, bounds and label arrays referenced by a
descriptor must outlive the registry.

## Identities

A metric's event id is the dictionary identity of `docs/EVENT_FORMAT.md` with kind 5, **level 2
(INFO, also the record header level)**, the module name, text = metric name and the signature of
the Metric record arguments: `uiu` (counter, up/down, gauge, high-water), `uiiu` (min/max),
`uuiu` followed by `iu` per bucket including the overflow bucket (histogram). The unit is the
dictionary entry's field-name string.

- `CLIO_METRIC_<TYPE>(var, "name", "unit")` (and `_M(module, ...)`) defines a `constexpr
  metric_descriptor var` whose id is computed at compile time and emits the dictionary entry. They
  work at namespace and block scope.
- A descriptor with `id = 0` gets its identity at registration (`metric_identity()`), computed
  with the same formula; the tests check that both agree and match an independent FNV computation.
- Labelled series use text `name{k1=v1,k2=v2}` (labels in descriptor order). Series registered at
  run time have no ELF dictionary entry; host tools can only name them if they know that text.

Compiled out (`CLIO_ENABLE_METRICS=0`, or `CLIO_MOD_METRICS_<mod>` / `CLIO_DEFAULT_METRICS` off),
a declaration macro defines an empty descriptor (no strings, no dictionary entry) and the update
macros `CLIO_METRIC_INC/ADD/SET/RECORD(handle, ...)` expand to `((void)0)` without evaluating
their arguments. The registry itself is ordinary code and stays available.

## Labels and cardinality

A descriptor may carry up to `CLIO_METRICS_MAX_LABELS` (default 4) `{key, value}` pairs; keys and
values are non-empty and must not contain `, = { }`. All series that share a module and name form
a family; registering a new label set when the family already has `max_series` series is
rejected with `no_space` and counted in `rejected_cardinality`. The cap is exact when
registrations of one family are not concurrent (register at start-up).

## Overflow and saturation

Per descriptor (`policy`):

- `saturate` (default, all types): a value that would leave its range stays at the limit and sets
  the saturated flag; the flag is sticky until `registry::reset_value()`.
- `wrap` (counters only): the counter wraps modulo its range and the flag is set on each wrap.

Ranges: values are stored in 64-bit atomics where they are lock-free (`CLIO_METRICS_ATOMIC64=1`:
x86-64, AArch64) and 32-bit atomics otherwise (Cortex-M, Cortex-A32). Counters are encoded as `i`,
so they stop at `INT64_MAX` (or `INT32_MAX` with 32-bit storage); signed values, sums and
min/max are clamped to the signed storage range, counts to the unsigned one. Histogram bucket
counts, count and sum saturate independently.

## Concurrency

All updates are lock-free (compare-and-swap or single atomic store), never block and never
allocate, and are safe from tasks and ISRs on cores with compare-and-swap:

- counter, up/down: exact under any interleaving (tested with 8 threads, exact totals).
- gauge: last writer wins.
- high-water: exact maximum.
- min/max: min, max and count are separate atomics. Each is exact; a snapshot taken during an
  update may see the new count with the old extreme or the reverse.
- histogram: each bucket, the count and the sum are independent atomics. **A snapshot is not
  atomic across buckets**: during concurrent `record()` calls the bucket total may differ from
  `count` (and from `sum`) by the number of calls in flight. After updates stop, all agree.
- `snapshot()` runs concurrently with updates; `add()` is lock-free (slot claimed with a CAS).

ARMv6-M (Cortex-M0/M0+) has no compare-and-swap and is not supported by the registry (it would
need `__atomic_*` helpers from the platform).

## Export (`clio::metrics_export`)

`export_metric(logger, snapshot)`, `export_all(logger, registry)` and `periodic_exporter`
(`poll(now)` exports the whole registry once per interval) encode the arguments above and publish
with `emit_raw` (header kind 5, level 2, module id and event id of the metric). A record larger than
`CLIO_MAX_EVENT_SIZE` is rejected with `no_space`, never truncated. Exports are task-context
operations (they encode up to `CLIO_MAX_EVENT_SIZE` bytes on the stack).

## Rates and deltas

- `rate_milli_per_second(prev_value, prev_ticks, cur_value, cur_ticks, frequency_hz, out)`: counter
  rate in thousandths of a unit per second, exact integer arithmetic (checked against 128-bit
  arithmetic in a randomized test). `corrupt` if the counter decreased (reset or wrap; restart the
  baseline), `invalid_argument` for an empty interval or unknown frequency, `no_space` on overflow.
- `delta(prev, cur, out)`: delta temporality from two cumulative snapshots of a counter, up/down
  counter or histogram; `corrupt` if a count decreased.

## OpenTelemetry notes

No protobuf or OTLP encoding is produced on the device; a host bridge can map records as follows.

- Temporality: snapshots and records are **cumulative** since registration (or the last
  `reset_value()`), i.e. OTLP `AGGREGATION_TEMPORALITY_CUMULATIVE` with the start time being the
  registration/reset time known to the application. `delta()` produces delta temporality; a
  device that exports deltas should call `reset_value()` only if it is the single reader.
- counter -> monotonic `Sum`; up/down -> non-monotonic `Sum` (UpDownCounter); gauge -> `Gauge`;
  high-water -> `Gauge` of the running maximum (no OTel instrument with that exact meaning);
  min/max -> not an OTel point type: map to two gauges or to the min/max fields of a summary.
- Histogram: Clio bounds are OTel *explicit bucket boundaries*. Bucket i counts values
  `bounds[i-1] < v <= bounds[i]` (upper bound inclusive, as in OTel); the final bucket with bound
  `INT64_MAX` on the wire is OTel's implicit `+Inf` bucket, so OTLP `explicit_bounds` are the finite
  bounds and `bucket_counts` has one more entry. `sum` and `count` map directly; values are
  integers in the metric's unit.
- A saturated flag means the value is a lower bound ("at least"); a bridge should mark the point
  (for example with a data-point flag or attribute) rather than report it as exact.
