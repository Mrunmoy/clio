# Example 12: Crash Capture & Host Symbolication

Demonstrates:
- Retained emergency crash store (`clio::crash::emergency_store`)
- Fault capture engine (`clio::crash::handle_fault`) with allowlisted stack snapshot
- Emergency polled text dump (`=== CRASH DUMP BEGIN ===`) and hex record output
- Post-reboot retained store recovery (`attach()` + `validate()` + `mark_persisted()`)

## Build, Capture & Host Symbolication

```bash
cmake --preset host-debug
cmake --build --preset host-debug --target clio_example_12_crash_capture
./build/host-debug/examples/clio_example_12_crash_capture /tmp/crash.clcr

# Decode the binary crash record on the host (add --elf firmware.elf for symbolication):
python3 -m clio_tools crash /tmp/crash.clcr

# Symbolicate against a matching ARM firmware ELF:
python3 -m clio_tools crash /tmp/crash.clcr \
    --elf path/to/firmware.elf \
    --toolchain-prefix arm-none-eabi-
```
