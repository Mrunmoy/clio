# Example 14: RTOS Integration (FreeRTOS, ThreadX, Zephyr)

Clio integrates with RTOS kernels solely through header-only injected interfaces
(`clio::context_source`, `clio::critical_section`, `clio::clock_source`, and `clio::trace::hooks`)
provided by `clio::adapters_rtos`:

- `freertos_app.cpp` — FreeRTOS wiring via `<clio/adapters/rtos/freertos.hpp>`
- `threadx_app.cpp` — Eclipse ThreadX wiring via `<clio/adapters/rtos/threadx.hpp>`
- `zephyr_app.cpp` — Zephyr RTOS wiring via `<clio/adapters/rtos/zephyr.hpp>`

Because these files include kernel-specific headers (`<FreeRTOS.h>`, `<tx_api.h>`,
`<zephyr/kernel.h>`), they are reference integration sources rather than host executables.

## Running the Real-Kernel RTOS Verification Suite

Clio includes a complete runnable multi-RTOS verification suite against real FreeRTOS (QEMU
Cortex-M3), Eclipse ThreadX (Linux POSIX port), and Zephyr (`native_sim`) kernels in
`tests/rtos/runtime/`:

```bash
./tests/rtos/runtime/run.sh
```

See `tests/rtos/runtime/freertos/`, `tests/rtos/runtime/threadx/`, and
`tests/rtos/runtime/zephyr/` for full build files and linker/Kconfig configurations.
