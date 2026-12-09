# Example 01: Minimal Logging

Demonstrates the smallest end-to-end Clio setup using caller-owned static buffers:
- `clio::buffer::mpsc_ring`
- `clio::log::logger` + `clio::log::emit_session()`
- `clio::sinks::dispatcher` with `clio::sinks::text_sink` and `clio::sinks::memory_sink`

## Build and Run

```bash
cmake --preset host-debug
cmake --build --preset host-debug --target clio_example_01_minimal_logging
./build/host-debug/examples/clio_example_01_minimal_logging /tmp/clio_minimal.cap
```

## Host Dictionary Extraction & Binary Decoding

Extract the compile-time dictionary embedded in the ELF `clio_dict` section and decode the binary
`CLIOCAP1` capture file on the host:

```bash
python3 -m clio_tools dict build/host-debug/examples/clio_example_01_minimal_logging \
    -o /tmp/clio_minimal.events.json

python3 -m clio_tools decode /tmp/clio_minimal.cap \
    --dictionary /tmp/clio_minimal.events.json
```

(If `host/` is installed via `pip install ./host`, replace `python3 -m clio_tools` with `clio`.)
