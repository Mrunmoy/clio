# Compatibility bridges

`src/compat` turns output written through the C library, through iostreams or through the POSIX
syslog API into Clio text records (kind 3). Each bridge is a separate library: linking it is what
enables it.

| target | what it provides |
|--------|------------------|
| `clio_compat_stdio` | newlib `_write`, picolibc `stdout`/`stderr` streams, `stdio_write()` |
| `clio_compat_iostream` | `log_streambuf`, `stream_redirect`, `install_terminate_hook` |
| `clio_compat_posix_syslog` | `clio_openlog` / `clio_syslog` / `clio_vsyslog` / `clio_setlogmask` / `clio_closelog`. The standard names are added only when the C library has no `<syslog.h>` (newlib, picolibc). |
| `clio_compat_posix_syslog_interpose` | Hosted only. Explicit interposition of the standard names, and of glibc's `__syslog_chk` / `__vsyslog_chk`, on glibc. Never linked unless the application asks. |

Each bridge records under a fixed module name: `stdio`, `iostream` or `syslog`. Their event ids
follow the identity rule in `EVENT_FORMAT.md`, with text `{}` and signature `s`, and the bridges
place matching dictionary entries for all nine levels, so host tools and the device text sink show
the module name. With `CLIO_ENABLE_STDIO_COMPAT=0` or `CLIO_ENABLE_SYSLOG_COMPAT=0` the bridges
behave as if no logger were installed.

## stdio (`clio/compat/stdio.hpp`)

### Integration

- **newlib** (arm-none-eabi, with or without `nano.specs`). `stdio_bridge.cpp` defines
  `extern "C" int _write(int, char*, int)`. newlib's `printf`, `puts`, `putchar`,
  `fprintf(stdout|stderr)` and libstdc++'s `std::cout`, `std::clog` and `std::cerr` (through
  stdio) all end in `_write`.

  The hook is in the same object file as `stdio_configure()`. Calling `stdio_configure()`
  (required) therefore pulls it out of the archive, ahead of libnosys' `_write`, whatever the link
  order. Checked by linking a `nano.specs` + `nosys.specs` program: the link map places `_write`
  in `stdio_bridge.o`. A `rdimon.specs` link also succeeds.
- **picolibc**. The same object defines `FILE *const stdout` and `stderr` as
  `FDEV_SETUP_STREAM` streams whose `put` function feeds `stdio_write()`. The application
  provides `stdin` if it reads. Do not combine this with a picolibc OS library (such as
  semihost) that defines `stdout` itself.
- **glibc** has no such hook. `stdio_write(fd, buf, len)`, the body of the hook, can be called
  directly, and that is how the host tests exercise it.

### Behaviour

- fd 1 becomes level INFO and fd 2 becomes ERROR (configurable).
- Bytes are assembled per stream into lines of `CLIO_COMPAT_STDIO_LINE` bytes (default 160) and
  emitted at `\n`. Longer lines are emitted in pieces, and the logger truncates and flags text
  beyond the record limit. `stdio_flush()` emits pending partial lines.
- Other descriptors go to `stdio_config::other_fd`. Without it the call returns -1 with `EBADF`.

### Modes when no logger is available

| mode | result |
|------|--------|
| `discard_and_succeed` (default) | Returns `len`, so printf keeps working. The bytes are counted in `discarded`. |
| `report_error` | Returns -1 with `errno = EIO`. newlib then sets the stream error flag, so `ferror(stdout)` sees it. |

If `raw_write` is configured, it counts as an output: the bytes go there instead of being
discarded or failing. A full ring is counted as discarded but is not reported to the caller,
because a printf caller cannot retry meaningfully.

### Recursion and feedback

- `stdio_write()` never waits. A write that finds its stream already being assembled, from
  re-entry or from a concurrent thread, emits its bytes immediately as a separate record
  (`fragments` statistic). Nothing recurses and nothing blocks. The concurrent test checks that
  no byte is lost.
- A sink that prints to stdout would log its own output again, in an endless cycle through the
  ring. Use one of these instead:
  - write sink output through a raw writer (for example `adapters::fd_text_write` or a UART
    driver);
  - use `stdio_bypass_write` as the `text_writer`;
  - wrap `dispatcher::drain()` in a `stdio_bypass` scope. Inside it, stdout and stderr bytes go to
    `raw_write` or are discarded. A bypass applies to the whole process.

### Cost

`stdio_write()` itself does not allocate and runs in O(bytes). Formatted stdio in front of it is
**not allocation-free and not ISR-safe**:

- In a `nano.specs` link of `printf`/`puts`/`fprintf`, the link map shows `__smakebuf_r`, which
  pulls in `_malloc_r` and `_sbrk`. newlib allocates the stream buffer (BUFSIZ) on first use.
  Floating-point conversion in the full newlib uses `_dtoa_r`, which allocates as well.
- The amount allocated at run time has **not** been measured on a target here. That is part of
  the QEMU acceptance run.
- `setvbuf(stdout, NULL, _IONBF, 0)` before the first output avoids the stream buffer.
- Never call printf from an ISR or a fault handler; it also takes newlib's reent lock.

Known toolchain issue, not Clio: on this Ubuntu arm-none-eabi toolchain, `nano.specs` together
with `<iostream>` fails to link (`__ssputws_r` is missing from `libc_nano`). The same program links
with the full newlib.

## iostream (`clio/compat/iostream.hpp`)

```cpp
char line[128];
clio::compat::log_streambuf buf(line, sizeof line, clio::level::info);
clio::compat::stream_redirect redirect(std::cout, buf); // restored at scope exit
std::cout << "value " << 42 << '\n';
```

- Lines are emitted at `\n` or when the buffer is full. `sync()` (from `std::flush`,
  `std::endl` or the unitbuf `std::cerr`) does **not** cut a line. Use `emit_partial()` for that;
  the destructor also emits what is pending. With no buffer (`nullptr, 0`), each write becomes
  one record.
- The put area is disabled, so every character reaches `overflow`/`xsputn`, which take a
  try-lock. A concurrent writer never blocks: it emits its bytes as a separate record.
- Nothing is redirected by default, and nothing is declared in namespace `std`.
- `install_terminate_hook(logger)` installs a `std::terminate` handler. It records a CRITICAL text
  record "std::terminate called" and then chains to the previous handler, or to `std::abort`.
  The record is in the ring: it survives the abort only if something drains it first or the
  flight recorder captures the ring. The death test checks that the record is emitted before the
  previous handler runs.
- The library is built with the embedded flags (`-fno-exceptions -fno-rtti`) and works with
  libstdc++ on targets too. ostream formatting itself may allocate (locale facets).

## POSIX syslog (`clio/compat/posix_syslog.h`, `.hpp`)

### Mapping

- Severity (`LOG_PRI`) maps to a Clio level by RFC 5424 section 6.2.1: `LOG_EMERG` to emergency
  ... `LOG_DEBUG` to debug.
- Records are text records in module `syslog`, with content `ident[pid]: message`:
  - `ident` comes from `openlog`;
  - `[pid]` appears only with `LOG_PID` and an injected `pid` provider.
- The facility is accepted, but no Clio record field carries it. A downstream syslog sink uses
  its own configured facility.

### API semantics

- `setlogmask(mask)` returns the old mask. A mask of 0 only queries. `LOG_MASK` and `LOG_UPTO`
  have their POSIX meaning, and masked messages are counted.
- `%m` expands to `strerror(errno)`, using the errno at entry. errno is preserved.
- `LOG_PERROR` copies the line to `perror_write` if one is injected. `LOG_CONS`, `LOG_NDELAY`,
  `LOG_ODELAY` and `LOG_NOWAIT` have no effect.

### Threads and context

- `syslog()` and `vsyslog()` are reentrant: they use stack buffers of `CLIO_COMPAT_SYSLOG_LINE`
  bytes, default 256, and longer messages are truncated. The settings are atomics.
- `openlog()` and `closelog()` are atomic, but they are not ordered with respect to concurrent
  `syslog()` calls. The ident string must stay valid until `closelog()`, as POSIX requires.
- None of these calls is ISR-safe, because `vsnprintf` may allocate and lock.

### Platforms

- **newlib and picolibc** have no `<syslog.h>`, so `clio_compat_posix_syslog` defines the
  standard names. Use `clio/compat/posix_syslog.h` for the constants. Verified by cross-compiling
  for arm-none-eabi with `nano.specs` and with `picolibc.specs`: the object exports `openlog`,
  `syslog`, `vsyslog`, `setlogmask` and `closelog`.
- **Linux with glibc**: the names are **not** linked by default. Link
  `clio::compat_posix_syslog_interpose` explicitly. Its symbols in the executable take precedence
  over `libc.so`, including the `_FORTIFY_SOURCE` entry points. glibc-internal callers of its own
  syslog are not redirected.

  `clio_compat_posix_syslog_tests` calls the real `<syslog.h>` names, including through a TU built
  with `-O2 -D_FORTIFY_SOURCE=2`, and checks the records that arrive in a `memory_sink`: levels,
  ident and pid, `vsyslog`, `setlogmask` masking, `%m`, truncation, and the no-logger case. If
  glibc's syslog ran instead, no record would arrive and the test would fail.

## Cross-compilation check

Each compat source, and the sinks and syslog sources, compiles for
`arm-none-eabi -mcpu=cortex-m4 -mthumb` with `-specs=nano.specs` and the full warning set with
`-Werror`. The stdio and syslog sources were also compiled with `-specs=picolibc.specs`. No
program was run on a target or under QEMU as part of this work.
