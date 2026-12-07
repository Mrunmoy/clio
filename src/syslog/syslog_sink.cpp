// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/syslog/syslog_sink.hpp"

#include "clio/sinks/text_format.hpp"

namespace clio::syslog
{

namespace
{
std::string_view put_hex(char* buf, std::uint32_t v, unsigned digits) noexcept
{
    static constexpr char k_hex[] = "0123456789abcdef";
    buf[0] = '0';
    buf[1] = 'x';
    for (unsigned i = 0; i < digits; ++i)
    {
        buf[2 + i] = k_hex[(v >> (4U * (digits - 1U - i))) & 0xFU];
    }
    return {buf, 2U + digits};
}

std::string_view put_dec(char* buf, std::size_t cap, std::uint64_t v) noexcept
{
    sinks::text_buffer t(buf, cap);
    t.put_u64(v);
    return t.view();
}
} // namespace

status syslog_sink::init(const sinks::transport& t, void* staging, std::size_t staging_size,
                         char* scratch, std::size_t scratch_bytes, const syslog_config& cfg,
                         sinks::stream_sink_config stream_cfg) noexcept
{
    const std::size_t max =
        cfg.max_message != 0
            ? cfg.max_message
            : (cfg.mode == transport_mode::udp ? k_min_receiver_size : k_recommended_size);
    if (scratch == nullptr || scratch_bytes < scratch_size(max) || max < 64 ||
        !valid_header_field(cfg.hostname, k_max_hostname) ||
        !valid_header_field(cfg.app_name, k_max_app_name) ||
        !valid_header_field(cfg.procid, k_max_procid) || static_cast<std::uint8_t>(cfg.fac) > 23 ||
        (!cfg.clio_sd_id.empty() && !valid_sd_id(cfg.clio_sd_id)) ||
        (cfg.domain_count != 0 && cfg.domains == nullptr))
    {
        return status::invalid_argument;
    }
    stream_cfg.datagram = cfg.mode == transport_mode::udp;
    stream_cfg.resync_delimiter = false;
    const status st = stream_sink::init(t, staging, staging_size, stream_cfg);
    if (st != status::ok)
    {
        return st;
    }
    m_cfg = cfg;
    m_max = max;
    m_scratch = scratch;
    m_dict = cfg.dict != nullptr ? *cfg.dict : sinks::dictionary::linked();
    m_rate_limited = 0;
    set_kind_mask(sinks::kind_bit(wire::kind::log) | sinks::kind_bit(wire::kind::event) |
                  sinks::kind_bit(wire::kind::text) | sinks::kind_bit(wire::kind::loss));
    return status::ok;
}

status syslog_sink::render(const wire::parsed_record& rec, char* dst, std::size_t cap,
                           std::size_t& len) noexcept
{
    len = 0;
    message m{};
    m.fac = m_cfg.fac;
    m.severity = sinks::kind_has_severity(rec.h.k)
                     ? to_syslog_severity(static_cast<level>(rec.h.lvl))
                     : to_syslog_severity(level::warning);
    m.hostname = m_cfg.hostname;
    m.app_name = m_cfg.app_name;
    m.procid = m_cfg.procid;

    const clock_domain* domain = nullptr;
    if ((rec.h.flags & wire::f_timestamp) != 0)
    {
        for (std::size_t i = 0; i < m_cfg.domain_count; ++i)
        {
            if (m_cfg.domains[i].id == rec.opt.clock_domain)
            {
                domain = &m_cfg.domains[i];
                break;
            }
        }
        if (domain != nullptr)
        {
            m.ts = timestamp_from_ticks(rec.opt.timestamp, *domain);
        }
    }

    sd_element sd[2];
    std::size_t sd_n = 0;
    sd_param tq[3];
    char accuracy[24];
    if (m.ts.present && m_cfg.time_quality)
    {
        std::size_t n = 0;
        const bool synced = domain->sync == sync_state::synchronised;
        tq[n++] = {"tzKnown", "1"}; // the TIMESTAMP is emitted in UTC (section 7.1.1)
        tq[n++] = {"isSynced", synced ? "1" : "0"};
        if (synced && domain->uncertainty_ns != 0xFFFFFFFFU)
        {
            tq[n++] = {"syncAccuracy",
                       put_dec(accuracy, sizeof accuracy, domain->uncertainty_ns / 1000U)};
        }
        sd[sd_n++] = {"timeQuality", tq, n};
    }

    sinks::dict_entry entry{};
    const bool have_entry =
        rec.h.event_id != 0 && m_dict.find(rec.h.event_id, rec.h.k, entry) == status::ok;
    std::string_view module_name;
    if (have_entry)
    {
        module_name = entry.module_name;
    }
    else if (rec.h.module != 0 && m_dict.module_name(rec.h.module, module_name) != status::ok)
    {
        module_name = {};
    }
    char msgid[k_max_msgid];
    if (m_cfg.msgid_from_module && !module_name.empty())
    {
        m.msgid = sanitize_header_field(module_name, msgid, sizeof msgid);
    }

    sd_param cp[3];
    char modbuf[12];
    char evbuf[12];
    char seqbuf[12];
    if (!m_cfg.clio_sd_id.empty())
    {
        cp[0] = {"module", module_name.empty() ? put_hex(modbuf, rec.h.module, 4) : module_name};
        cp[1] = {"event", put_hex(evbuf, rec.h.event_id, 8)};
        cp[2] = {"seq", put_dec(seqbuf, sizeof seqbuf, rec.h.sequence)};
        sd[sd_n++] = {m_cfg.clio_sd_id, cp, 3};
    }
    m.sd = sd;
    m.sd_count = sd_n;

    // MSG: rendered into the first half of the scratch buffer.
    sinks::format_options fo;
    fo.timestamp = false;
    fo.level = false;
    fo.module = false;
    fo.newline = false;
    sinks::text_buffer text(m_scratch, m_max);
    const status fs = sinks::format_record(rec, m_dict, fo, text);
    if (fs == status::corrupt)
    {
        return fs;
    }
    m.msg = text.view();
    m.msg_utf8 = m_cfg.utf8_bom && valid_utf8(m.msg);
    const std::size_t limit = cap < m_max ? cap : m_max;
    const status st = format(m, dst, limit, len);
    if (st == status::ok && fs == status::truncated)
    {
        return status::truncated;
    }
    return st;
}

status syslog_sink::encode(const wire::parsed_record& rec, bytes_view) noexcept
{
    if (m_cfg.limiter != nullptr && !m_cfg.limiter->try_acquire())
    {
        ++m_rate_limited;
        return status::busy; // counted as dropped
    }
    char* out = m_scratch + m_max;
    const std::size_t out_cap = m_max + 24;
    std::size_t len = 0;
    const status st = render(rec, out, m_max, len);
    if (!ok(st))
    {
        // no_space here means max_message cannot hold HEADER and STRUCTURED-DATA: a
        // configuration fault, reported as failed rather than as a transient drop.
        return st == status::no_space ? status::invalid_argument : st;
    }
    if (m_cfg.mode == transport_mode::udp)
    {
        const status sst = stage(reinterpret_cast<const std::uint8_t*>(out), len);
        return sst == status::ok ? st : sst;
    }
    std::size_t framed = 0;
    const status fst = frame_octet_counted({out, len}, out, out_cap, framed);
    if (fst != status::ok)
    {
        return fst;
    }
    const status sst = stage(reinterpret_cast<const std::uint8_t*>(out), framed);
    return sst == status::ok ? st : sst;
}

} // namespace clio::syslog
