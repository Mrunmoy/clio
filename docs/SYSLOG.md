# Syslog (RFC 5424)

`clio::syslog` (target `clio_syslog`, depends on `clio::sinks` and `clio::core`) formats Clio
records as RFC 5424 messages, frames them for each transport, validates messages strictly and
limits the message rate. Headers live in `src/syslog/include/clio/syslog/`.

The implementation follows RFC 5424 (protocol), RFC 3339 (timestamps), RFC 5426 (UDP),
RFC 6587 (TCP) and RFC 5425 (TLS). **RFC 5848 (signed syslog messages) is not implemented**:
Clio neither produces nor verifies signature blocks.

## Message format (`rfc5424.hpp`)

`format(message, dst, cap, len)` writes
`<PRI>1 TIMESTAMP HOSTNAME APP-NAME PROCID MSGID STRUCTURED-DATA [SP MSG]` (section 6).

| field | rule |
|-------|------|
| PRI | `facility * 8 + severity` (section 6.2.1); facility 0..23, severity 0..7; no leading zeros |
| VERSION | `1` (section 6.2.2) |
| TIMESTAMP | RFC 3339 profile of section 6.2.3: upper-case `T`/`Z`, at most 6 fraction digits, no leap seconds, years 0000..9999. `-` (NILVALUE) when no wall-clock time is available |
| HOSTNAME / APP-NAME / PROCID / MSGID | PRINTUSASCII, at most 255 / 48 / 128 / 32 octets; empty means NILVALUE |
| STRUCTURED-DATA | SD-IDs are IANA-registered (`timeQuality`, `origin`, `meta`) or `name@<PEN>`; each SD-ID appears once (6.3.2); SD-NAMEs are 1..32 PRINTUSASCII without `=`, SP, `]`, `"`; PARAM-VALUE is shortest-form UTF-8 with `"`, `\` and `]` escaped (6.3.3) |
| MSG | optional; with `msg_utf8` it is prefixed by the BOM and must be valid UTF-8 (6.4) |

Invalid input is rejected with `invalid_argument`, never repaired silently.
`sanitize_header_field` exists for callers who want repair: it replaces non-PRINTUSASCII octets
with `_` and cuts at the limit. If the destination is too small, MSG is cut at the end (6.1),
on a UTF-8 character boundary when `msg_utf8` is set, and `format` returns `truncated`. If HEADER
plus STRUCTURED-DATA alone do not fit, it returns `no_space`.

### Time stamps

`timestamp_from_ticks(ticks, domain)` returns a time only for `clock_kind::realtime_unix`
domains. The ticks are scaled by `frequency_hz`, where 0 means nanoseconds. For every other
domain kind the result is NILVALUE, because a monotonic or raw counter is not system time
(6.2.3: "MUST use the NILVALUE ... if incapable of obtaining system time"). Clio never invents
a wall-clock time. Timestamps are emitted in UTC (`Z`).

## Framing

| transport | framing | default maximum SYSLOG-MSG |
|-----------|---------|----------------------------|
| UDP, RFC 5426 | One message per datagram (3.1), no framing. | 480 octets: every IPv4 receiver must accept 480 (3.2) and RFC 5426 recommends it when the path MTU is unknown. Receivers SHOULD accept 2048. IPv6 receivers MUST accept 1180. |
| TCP, RFC 6587 | Octet counting, `MSG-LEN SP SYSLOG-MSG` (3.4.1). Non-transparent (LF) framing is not produced. | 2048 octets |
| TLS, RFC 5425 | The same `MSG-LEN SP SYSLOG-MSG` frame (4.3). Clio contains no TLS stack: the injected transport is the application's TLS session. | 2048 octets (4.3.1: MUST accept 2048, SHOULD 8192) |

You can override the defaults with `syslog_config::max_message`.

## Syslog sink (`syslog_sink.hpp`)

`syslog_sink` derives from `sinks::stream_sink`, so staging, backpressure, disconnection and
reconnection behave as described in `SINKS.md`. Two things differ:

- No 0x00 resynchronisation byte is sent, because it would corrupt an octet-counted stream.
- A reconnection drops the partly sent frame.

Field mapping:

| field | source |
|-------|--------|
| PRI | configured facility, and severity from the record level (TRACE and DEBUG map to 7). Loss records use WARNING. |
| TIMESTAMP | record time stamp, if the record's clock domain is listed in `syslog_config::domains` and is `realtime_unix`; otherwise `-` |
| HOSTNAME / APP-NAME / PROCID | configuration, validated in `init()` |
| MSGID | module name from the dictionary, sanitised; `-` if unknown |
| STRUCTURED-DATA | `[timeQuality tzKnown="1" isSynced=".." syncAccuracy=".."]` when a timestamp is present (7.1). `syncAccuracy` appears only when synchronised and the uncertainty is known. Plus `[<clio_sd_id> module=".." event="0x.." seq=".."]` if `clio_sd_id` is configured. Use your own private enterprise number: 32473 is the documentation example. |
| MSG | `sinks::format_record` output without prefix: the same text the text sink prints |

Records of kind log, event, text and loss are taken by default.

Outcomes:

- The scratch memory must hold `syslog_sink::scratch_size(max_message)` bytes.
- If `max_message` cannot hold HEADER and STRUCTURED-DATA, the record counts as *failed* (a
  configuration fault), not as dropped.
- With `syslog_config::limiter`, messages over the token-bucket rate count as *dropped*, and
  `rate_limited()` counts them separately.

Context: consumer context only.

## Rate limiting (`rate_limiter.hpp`)

`token_bucket` takes an injected `clock_source` with a known frequency, a rate per second and a
burst size. It uses integer arithmetic only. Fractional refills carry over exactly, a clock
narrower than 64 bits wraps correctly, and very large elapsed times saturate instead of
overflowing. It is not thread-safe.

## Strict parser (`parser.hpp`)

`parse(text, parsed_message&)` accepts exactly the section 6 ABNF plus the MUST rules above. It
returns `corrupt` for anything else, and `unsupported` for a well-formed message whose VERSION is
not 1. It is meant for validation and tests: it does not try to recover. Helpers:

- `parse_timestamp`;
- `for_each_sd_param`;
- `unescape_param_value` (invalid escapes stay literal, 6.3.3);
- `parse_octet_counted` (RFC 6587 3.4.1).

## Tests

All in `src/syslog/tests/`, with RFC section numbers cited in the code.

- `test_rfc5424.cpp`:
  - PRI examples (6.2.1);
  - the four section 6.5 examples reproduced byte for byte;
  - escaping round trip (6.3.3);
  - field and SD rule rejections;
  - truncation at the end on a character boundary;
  - 20 000 random timestamps compared against libc `gmtime_r` and parsed back;
  - timestamp edge cases;
  - realtime versus non-realtime domains;
  - octet counting.
- `test_parser.cpp`: the section 6.5 examples, example 3 of 6.3.5 (`]SP[` ends SD), more than 50
  malformed messages each naming the rule it breaks, edge values, and 50 000 random mutations
  (deterministic, no crash; accepted messages keep their invariants).
- `test_rate_limiter.cpp`: burst and steady rate, exact fractional refill against a model,
  counter wrap, saturation.
- `test_syslog_sink.cpp`: record-to-message mapping checked with the strict parser, NILVALUE
  without a realtime clock, the UDP size limit and truncation, TCP octet counting under partial
  writes, rate limiting, configuration validation.

### rsyslog interoperability

`tests/interop/syslog/run.sh <clio_syslog_interop_sender>` (CTest: `clio_syslog_rsyslog_interop`)
does the following:

1. Starts the real `rsyslogd` as the current user with a private configuration: `imudp` and
   `imtcp` on free 127.0.0.1 ports, where `imtcp` accepts octet-counted framing. A JSON template
   writes `%pri%`, `%timereported:::date-rfc3339%`, `%hostname%`, `%app-name%`, `%procid%`,
   `%msgid%`, `%structured-data%` and `%msg%` to a file.
2. Runs the sender. It sends through `clio_adapters_posix` (`udp_socket`, `tcp_socket`):
   - records of every level from macros, events, text records with `"`, `\`, `]` and UTF-8, and a
     record whose clock is monotonic, so it carries a NILVALUE timestamp;
   - four hand-built messages with escaped SD values and several facilities;
   - everything over UDP and over TCP, with the TCP sink adding the UTF-8 BOM.
3. `verify.py` parses the recorded sent bytes with its own RFC 5424 parser and compares every
   field with what rsyslog parsed. Timestamps are compared as instants. It exits non-zero on any
   missing, extra or mismatching message.

Last run in this container (rsyslogd 8.2312.0): 30 messages sent (15 UDP, 15 TCP), 30 received
and compared, 0 failures. rsyslog keeps the BOM at the start of `%msg%`; the verifier strips it
before comparing.
