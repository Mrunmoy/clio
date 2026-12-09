# Example 09: Binary Tracing & W3C Distributed Context

Demonstrates:
- Synchronous scopes (`CLIO_TRACE_SCOPE`), instant events (`CLIO_TRACE_INSTANT`), counters
  (`CLIO_TRACE_COUNTER`), and asynchronous spans (`CLIO_TRACE_ASYNC_BEGIN`/`END`)
- W3C Trace Context (`traceparent` / `tracestate`) creation, formatting, parsing, and child span
  emission (`CLIO_DISTRIBUTED_SPAN`)
- Host export to Perfetto / Chrome Trace Event JSON and Common Trace Format (CTF)

## Build, Capture & Export

```bash
cmake --preset host-debug
cmake --build --preset host-debug --target clio_example_09_tracing_distributed
./build/host-debug/examples/clio_example_09_tracing_distributed /tmp/clio_trace.cap

# 1. Extract dictionary from the ELF:
python3 -m clio_tools dict build/host-debug/examples/clio_example_09_tracing_distributed \
    -o /tmp/clio_trace.events.json

# 2. Export to Perfetto / Chrome Trace Event JSON (open in ui.perfetto.dev):
python3 -m clio_tools trace /tmp/clio_trace.cap -d /tmp/clio_trace.events.json \
    --format perfetto -o /tmp/clio_trace.perfetto.json

# 3. Export to Common Trace Format (CTF 1.8) for Trace Compass / Babeltrace:
python3 -m clio_tools trace /tmp/clio_trace.cap -d /tmp/clio_trace.events.json \
    --format ctf -o /tmp/clio_trace_ctf
```
