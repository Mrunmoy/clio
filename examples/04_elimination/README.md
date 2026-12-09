# Example 04: Complete Elimination (`CLIO_ENABLE=0`)

Demonstrates zero-overhead elimination of Clio logging, structured events, tracing, and profiling
when compiled with `CLIO_PROFILE=release-silent` (or `CLIO_ENABLE=0`):
- Every instrumentation macro expands to an unevaluated expression (zero argument evaluation).
- No Clio runtime libraries are linked and no `clio_dict` section or `clio::` symbols are emitted.

## Verify Elimination

```bash
cmake --preset host-debug
cmake --build --preset host-debug --target clio_example_04_elimination
./build/host-debug/examples/clio_example_04_elimination

# Confirm zero Clio symbols and no clio_dict section:
nm -C build/host-debug/examples/clio_example_04_elimination | grep -i clio || echo "Zero Clio symbols"
readelf -S build/host-debug/examples/clio_example_04_elimination | grep clio_dict || echo "No clio_dict section"
```

For a whole-project silent release build:

```bash
cmake -B build/release-silent -G Ninja -DCLIO_PROFILE=release-silent
```
