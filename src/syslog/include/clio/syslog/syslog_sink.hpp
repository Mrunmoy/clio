// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Sink that turns Clio records into RFC 5424 messages and sends them through an injected
// transport: one message per datagram (RFC 5426), or octet-counted frames (RFC 6587 section
// 3.4.1) on a byte stream, which is also the RFC 5425 TLS framing. Clio contains no TLS stack:
// for RFC 5425 the injected transport is the application's TLS session.
//
// Mapping (docs/SYSLOG.md): PRI = facility * 8 + severity (severity from the record level,
// RFC 5424 section 6.2.1); TIMESTAMP from the record time stamp only when its clock domain is
// realtime_unix, otherwise NILVALUE (section 6.2.3); HOSTNAME / APP-NAME / PROCID from the
// configuration; MSGID = module name from the dictionary (or NILVALUE); MSG = the record
// rendered by clio::sinks::format_record. Optional SD elements: timeQuality (section 7.1) and a
// Clio element under a configured private SD-ID (module, event id, sequence).
//
// Inherits the staging, backpressure and reconnection behaviour of clio::sinks::stream_sink.
// A reconnection drops the partly sent frame; no 0x00 resynchronisation byte is sent (it would
// corrupt an octet-counted stream). Context: consumer context only (consume / poll / flush).

#pragma once

#include "clio/sinks/dictionary.hpp"
#include "clio/sinks/stream_sink.hpp"
#include "clio/syslog/rate_limiter.hpp"
#include "clio/syslog/rfc5424.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace clio::syslog
{

enum class transport_mode : std::uint8_t
{
    udp = 0,               // RFC 5426: one message per datagram, no framing
    tcp_octet_counted = 1, // RFC 6587 section 3.4.1
    tls_octet_counted = 2, // RFC 5425 section 4.3 (TLS provided by the transport)
};

struct syslog_config
{
    transport_mode mode = transport_mode::udp;
    facility fac = facility::user;
    std::string_view hostname; // validated: 1*255 PRINTUSASCII or empty (NILVALUE)
    std::string_view app_name; // 1*48
    std::string_view procid;   // 1*128
    // Largest SYSLOG-MSG (without the octet-count prefix). 0 selects 480 for UDP (RFC 5426
    // section 3.2, safe for any IPv4 path) and 2048 for streams (RFC 5425 section 4.3.1).
    std::size_t max_message = 0;
    // Clock domains known to the application (session metadata), used to decide whether a
    // record time stamp is wall-clock time.
    const clock_domain* domains = nullptr;
    std::size_t domain_count = 0;
    bool time_quality = true;    // add [timeQuality ...] when TIMESTAMP is present
    std::string_view clio_sd_id; // e.g. "clio@<your PEN>"; empty: no Clio SD element
    bool msgid_from_module = true;
    bool utf8_bom = false;           // mark MSG as UTF-8 (section 6.4); text is validated first
    token_bucket* limiter = nullptr; // optional rate limit; excess counted as dropped
    const sinks::dictionary* dict = nullptr; // nullptr: dictionary::linked()
};

class syslog_sink final : public sinks::stream_sink
{
public:
    // Bytes of scratch memory init() needs for a configuration.
    [[nodiscard]] static constexpr std::size_t scratch_size(std::size_t max_message) noexcept
    {
        return 2 * max_message + 24;
    }

    // Records of kind log, event, text and loss are taken by default (set_kind_mask to change).
    [[nodiscard]] status init(const sinks::transport& t, void* staging, std::size_t staging_size,
                              char* scratch, std::size_t scratch_bytes, const syslog_config& cfg,
                              sinks::stream_sink_config stream_cfg = {}) noexcept;

    [[nodiscard]] std::uint32_t rate_limited() const noexcept
    {
        return m_rate_limited;
    }
    [[nodiscard]] std::size_t max_message() const noexcept
    {
        return m_max;
    }

    // Builds the RFC 5424 message for a record into dst (exposed for tests and for callers that
    // send messages themselves). Returns ok / truncated / an error.
    status render(const wire::parsed_record& rec, char* dst, std::size_t cap,
                  std::size_t& len) noexcept;

protected:
    status encode(const wire::parsed_record& rec, bytes_view raw) noexcept override;

private:
    syslog_config m_cfg{};
    sinks::dictionary m_dict{};
    char* m_scratch = nullptr;
    std::size_t m_max = 0;
    std::uint32_t m_rate_limited = 0;
};

} // namespace clio::syslog
