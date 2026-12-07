# Configuration

Clio has two layers of control:

1. **Compile time** decides what exists in the binary. Anything compiled out has no code,
   strings, dictionary entries or symbols, and its arguments are never evaluated
   (verified by `tests/elimination`, see ELIMINATION.md).
2. **Run time** (`clio::log::filter`) can only narrow what was compiled in. A filtered call site
   costs one relaxed atomic load and a compare; its arguments are not evaluated.

All compile-time configuration ends up in one generated header, `clio_generated_config.h`,
exposed through the `clio::config` interface target. Every Clio library and every
instrumented target links it, so all translation units agree.

## Deployment profiles

`-DCLIO_PROFILE=<name>` sets defaults; any option given explicitly wins.

| Profile | Effect |
|---|---|
| `release-silent` | `CLIO_ENABLE=OFF`: everything compiled out, application code unchanged |
| `release` | log level WARNING; tracing, metrics, profiling, flight recorder, distributed tracing, stdio and syslog compatibility off |
| `production` | log level NOTICE; tracing and profiling off |
| `debug` | log level DEBUG; profiling off |
| `trace` | log level TRACE; everything on |
| `custom` (default) | the options below as given |

## Global options

| Option | Default | Meaning |
|---|---|---|
| `CLIO_ENABLE` | ON | Master switch |
| `CLIO_ENABLE_<FEATURE>` | ON | LOGGING, BINARY_LOGGING, TRACING, METRICS, PROFILING, FLIGHT_RECORDER, CRASH_CAPTURE, PERSISTENCE, RUNTIME_FILTERING, STDIO_COMPAT, SYSLOG_COMPAT, DISTRIBUTED_TRACING |
| `CLIO_DEFAULT_LOG_LEVEL` | INFO | Level compiled in for modules that are not registered (TRACE ... EMERGENCY, OFF) |
| `CLIO_DEFAULT_TRACE/PROFILE/METRICS` | ON | Features for unregistered modules |
| `CLIO_ENABLE_SOURCE_LOCATION` | ON | file:line in dictionary entries (host side only) |
| `CLIO_ENABLE_FLOAT_ARGS` | ON | Allow float/double arguments |
| `CLIO_DISABLED_TYPECHECK` | ON | Disabled call sites still type-check their arguments in an unevaluated operand |
| `CLIO_MAX_EVENT_SIZE` | 256 | Largest encoded record (bytes) |
| `CLIO_MAX_STRING_ARG` | 64 | Longest string copied into a record; longer ones are cut and flagged |
| `CLIO_MAX_MODULES` | 32 | Runtime filter slots |
| `CLIO_MAX_SINKS` | 4 | Sinks per dispatcher |
| `CLIO_MAX_METRICS` | 64 | Metrics per registry |
| `CLIO_MAX_TRACE_CONTEXTS` | 16 | Concurrent open spans per tracer |

Module-local limits that are plain preprocessor defaults today (define them on the compiler
command line to change them): `CLIO_TRACE_MAX_DEPTH`, `CLIO_TRACE_MAX_CORES`,
`CLIO_METRICS_MAX_BUCKETS`, `CLIO_METRICS_MAX_LABELS`, `CLIO_METRICS_ATOMIC64`,
`CLIO_TRACESTATE_MAX_BYTES`.

## Per-module configuration

```cmake
clio_register_module(NAME storage LEVEL DEBUG TARGET storage_service)
clio_register_module(NAME network LEVEL ERROR TRACE OFF PROFILE OFF TARGET net_stack)
```

- `LEVEL` is the lowest level compiled in for that module (`OFF` removes all its logging).
- `TRACE`, `PROFILE`, `METRICS` default to the `CLIO_DEFAULT_*` values.
- `TARGET` sets `CLIO_MODULE_NAME` for those targets, so plain `CLIO_INFO(...)` belongs to the
  module, and links `clio::config`. Code can also name the module explicitly:
  `CLIO_LOG_M(storage, DEBUG, "...", ...)`.
- Cache overrides without editing CMake files: `-DCLIO_LOG_STORAGE=WARNING`,
  `-DCLIO_TRACE_NETWORK=ON`.
- Restrict which Clio library directories build: `-DCLIO_MODULE_FILTER="core;buffer;log"`.

Configure prints the resulting table ("Clio modules: storage: log>=DEBUG trace ...").

## Using Clio from another project

- **add_subdirectory / FetchContent** (recommended for firmware): your
  `clio_register_module` calls shape the generated header. Call them anywhere in the project;
  the header is generated at the end of configuration.
- **find_package(clio)** from an installed package: the installed `clio_generated_config.h`
  is the one the package was built with, so the module table is fixed. Use this for hosted
  tools and services, not for per-firmware tuning.

## Linker scripts

The dictionary section `clio_dict` holds format strings and metadata that host tools read
from the ELF. `cmake/clio_dict.ld` places it as non-allocated INFO so it costs no target
memory (recommended). `cmake/clio_dict_alloc.ld` places it in flash with
`__start_clio_dict`/`__stop_clio_dict`, needed only for on-device dictionary lookup.
