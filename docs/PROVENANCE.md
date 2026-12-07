# Provenance

- **Clio** is original work under the MIT licence (LICENSE), written for this repository in
  December 2026.
- **Elysium** (ms-os, MIT, same author) was used as a read-only reference for crash
  diagnostics. No file was copied. Register names, the text dump markers and line formats were
  kept so existing tooling (`crash_monitor.py`) keeps working. The file-by-file mapping and
  every behavioural change are in CRASH_CAPTURE.md ("Provenance"). The journal's corruption
  handling also deliberately differs from Elysium's crash ring (see JOURNAL.md). The Elysium
  source used was a supplied archive (sha256
  `9838483f79e126d6ab46b8493e0491a79f3989610e70e9d6c42e808bff50710d`); it is not, and must not
  be, committed to this repository.
- **Charon and Iris** (MIT, same author) supplied repository conventions only: preset names,
  `tools/build.sh` / `tools/release.sh`, the release workflow pattern, `.clang-format` and
  LICENSE text.
- **Specifications**: redistributable ones (IETF RFCs, W3C Trace Context, OTLP and Perfetto
  protos, DWARF 5, Arm semihosting) are committed unmodified in `specs/reference/` with their
  licences listed. Others are only referenced (tools/specifications.json) and fetched to the
  gitignored `specs/downloads/`.
- **Third-party code at build time**: GoogleTest (BSD-3-Clause), fetched by CMake when not
  installed, test-only. Host tools optionally use pyelftools, pyserial, perfetto,
  opentelemetry-proto and protobuf (all permissive licences) as declared in host/pyproject.toml.
