// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/syslog/rfc5424.hpp"

#include <cstring>

namespace clio::syslog
{

namespace
{
class out_buf
{
public:
    out_buf(char* dst, std::size_t cap) noexcept
        : m_dst(dst)
        , m_cap(cap)
    {
    }
    void put(char c) noexcept
    {
        if (m_len < m_cap)
        {
            m_dst[m_len] = c;
        }
        else
        {
            m_overflow = true;
        }
        ++m_len;
    }
    void put(std::string_view s) noexcept
    {
        for (char c : s)
        {
            put(c);
        }
    }
    void put_uint(std::uint64_t v, unsigned min_digits = 1) noexcept
    {
        char tmp[24];
        unsigned n = 0;
        do
        {
            tmp[n++] = static_cast<char>('0' + v % 10U);
            v /= 10U;
        } while (v != 0 && n < sizeof tmp);
        while (n < min_digits && n < sizeof tmp)
        {
            tmp[n++] = '0';
        }
        while (n > 0)
        {
            put(tmp[--n]);
        }
    }
    [[nodiscard]] std::size_t size() const noexcept
    {
        return m_len;
    }
    [[nodiscard]] bool overflow() const noexcept
    {
        return m_overflow;
    }

private:
    char* m_dst;
    std::size_t m_cap;
    std::size_t m_len = 0;
    bool m_overflow = false;
};

// Days since 1970-01-01 to civil date (H. Hinnant's algorithm, proleptic Gregorian).
void civil_from_days(std::int64_t z, std::int64_t& y, unsigned& m, unsigned& d) noexcept
{
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = static_cast<std::int64_t>(yoe) + era * 400 + (m <= 2 ? 1 : 0);
}

std::size_t utf8_seq_len(unsigned char c) noexcept
{
    if (c < 0x80U)
    {
        return 1;
    }
    if (c >= 0xC2U && c <= 0xDFU)
    {
        return 2;
    }
    if (c >= 0xE0U && c <= 0xEFU)
    {
        return 3;
    }
    if (c >= 0xF0U && c <= 0xF4U)
    {
        return 4;
    }
    return 0;
}

constexpr std::string_view k_bom{"\xEF\xBB\xBF", 3};
} // namespace

bool valid_sd_name(std::string_view s) noexcept
{
    if (s.empty() || s.size() > k_max_sd_name)
    {
        return false;
    }
    for (char c : s)
    {
        if (!is_printusascii(c) || c == '=' || c == ']' || c == '"')
        {
            return false;
        }
    }
    return true;
}

bool valid_sd_id(std::string_view s) noexcept
{
    if (!valid_sd_name(s))
    {
        return false;
    }
    const std::size_t at = s.find('@');
    if (at == std::string_view::npos)
    {
        return s == "timeQuality" || s == "origin" || s == "meta";
    }
    if (at == 0 || at + 1 >= s.size())
    {
        return false;
    }
    const std::string_view pen = s.substr(at + 1);
    bool digit_seen = false;
    for (char c : pen)
    {
        if (c >= '0' && c <= '9')
        {
            digit_seen = true;
        }
        else if (c == '.' && digit_seen)
        {
            digit_seen = false;
        }
        else
        {
            return false;
        }
    }
    return digit_seen;
}

bool valid_header_field(std::string_view s, std::size_t max) noexcept
{
    if (s.size() > max)
    {
        return false;
    }
    for (char c : s)
    {
        if (!is_printusascii(c))
        {
            return false;
        }
    }
    return true;
}

bool valid_utf8(std::string_view s) noexcept
{
    std::size_t i = 0;
    while (i < s.size())
    {
        const auto c = static_cast<unsigned char>(s[i]);
        const std::size_t n = utf8_seq_len(c);
        if (n == 0 || i + n > s.size())
        {
            return false;
        }
        for (std::size_t k = 1; k < n; ++k)
        {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0U) != 0x80U)
            {
                return false;
            }
        }
        if (n >= 3)
        {
            const auto c1 = static_cast<unsigned char>(s[i + 1]);
            // Overlong (E0 < A0, F0 < 90), surrogates (ED >= A0), above U+10FFFF (F4 >= 90).
            if ((c == 0xE0U && c1 < 0xA0U) || (c == 0xEDU && c1 >= 0xA0U) ||
                (c == 0xF0U && c1 < 0x90U) || (c == 0xF4U && c1 >= 0x90U))
            {
                return false;
            }
        }
        i += n;
    }
    return true;
}

std::string_view sanitize_header_field(std::string_view in, char* dst, std::size_t max) noexcept
{
    const std::size_t n = in.size() < max ? in.size() : max;
    for (std::size_t i = 0; i < n; ++i)
    {
        dst[i] = is_printusascii(in[i]) ? in[i] : '_';
    }
    return {dst, n};
}

timestamp timestamp_from_ticks(std::uint64_t ticks, const clock_domain& d) noexcept
{
    timestamp ts{};
    if (d.kind != clock_kind::realtime_unix)
    {
        return ts;
    }
    const std::uint64_t f = d.frequency_hz != 0 ? d.frequency_hz : 1000000000U;
    const std::uint64_t secs = ticks / f;
    const std::uint64_t rem = ticks % f;
    ts.present = true;
    ts.unix_seconds = static_cast<std::int64_t>(secs);
    // rem < f, so rem * 1e6 overflows only for f > 1.8e13 Hz; scale down first in that case.
    ts.microseconds = f <= 18000000000000ULL ? static_cast<std::uint32_t>(rem * 1000000U / f)
                                             : static_cast<std::uint32_t>(rem / (f / 1000000U));
    ts.frac_digits = f >= 1000000U ? 6 : (f >= 1000U ? 3 : 0);
    return ts;
}

std::size_t format_timestamp(const timestamp& ts, char* dst, std::size_t cap) noexcept
{
    out_buf o(dst, cap);
    std::int64_t y = 0;
    unsigned mon = 0;
    unsigned day = 0;
    std::int64_t local = ts.unix_seconds + static_cast<std::int64_t>(ts.offset_minutes) * 60;
    std::int64_t days = local / 86400;
    std::int64_t sod = local % 86400;
    if (sod < 0)
    {
        sod += 86400;
        --days;
    }
    civil_from_days(days, y, mon, day);
    const bool valid = ts.present && y >= 0 && y <= 9999 && ts.microseconds < 1000000U &&
                       ts.frac_digits <= 6 && ts.offset_minutes > -24 * 60 &&
                       ts.offset_minutes < 24 * 60;
    if (!valid)
    {
        o.put('-');
    }
    else
    {
        o.put_uint(static_cast<std::uint64_t>(y), 4);
        o.put('-');
        o.put_uint(mon, 2);
        o.put('-');
        o.put_uint(day, 2);
        o.put('T');
        o.put_uint(static_cast<std::uint64_t>(sod / 3600), 2);
        o.put(':');
        o.put_uint(static_cast<std::uint64_t>((sod / 60) % 60), 2);
        o.put(':');
        o.put_uint(static_cast<std::uint64_t>(sod % 60), 2);
        if (ts.frac_digits > 0)
        {
            std::uint32_t frac = ts.microseconds;
            for (unsigned i = ts.frac_digits; i < 6; ++i)
            {
                frac /= 10U;
            }
            o.put('.');
            o.put_uint(frac, ts.frac_digits);
        }
        if (ts.offset_minutes == 0)
        {
            o.put('Z');
        }
        else
        {
            const int off = ts.offset_minutes < 0 ? -ts.offset_minutes : ts.offset_minutes;
            o.put(ts.offset_minutes < 0 ? '-' : '+');
            o.put_uint(static_cast<std::uint64_t>(off / 60), 2);
            o.put(':');
            o.put_uint(static_cast<std::uint64_t>(off % 60), 2);
        }
    }
    return o.overflow() ? 0 : o.size();
}

status format(const message& m, char* dst, std::size_t cap, std::size_t& len) noexcept
{
    len = 0;
    if (static_cast<std::uint8_t>(m.fac) > 23 || m.severity > 7 ||
        !valid_header_field(m.hostname, k_max_hostname) ||
        !valid_header_field(m.app_name, k_max_app_name) ||
        !valid_header_field(m.procid, k_max_procid) || !valid_header_field(m.msgid, k_max_msgid))
    {
        return status::invalid_argument;
    }
    if (m.sd_count != 0 && m.sd == nullptr)
    {
        return status::invalid_argument;
    }
    for (std::size_t i = 0; i < m.sd_count; ++i)
    {
        const sd_element& e = m.sd[i];
        if (!valid_sd_id(e.id) || (e.count != 0 && e.params == nullptr))
        {
            return status::invalid_argument;
        }
        for (std::size_t j = 0; j < i; ++j)
        {
            if (m.sd[j].id == e.id)
            {
                return status::invalid_argument; // section 6.3.2: SD-ID at most once
            }
        }
        for (std::size_t p = 0; p < e.count; ++p)
        {
            if (!valid_sd_name(e.params[p].name) || !valid_utf8(e.params[p].value))
            {
                return status::invalid_argument;
            }
        }
    }
    if (m.msg_utf8 && !valid_utf8(m.msg))
    {
        return status::invalid_argument;
    }

    out_buf o(dst, cap);
    auto field = [&](std::string_view v) noexcept
    {
        o.put(' ');
        o.put(v.empty() ? std::string_view("-") : v);
    };
    o.put('<');
    o.put_uint(pri(m.fac, m.severity));
    o.put('>');
    o.put_uint(k_version);
    char tsbuf[40];
    const std::size_t tslen = format_timestamp(m.ts, tsbuf, sizeof tsbuf);
    field(std::string_view(tsbuf, tslen));
    field(m.hostname);
    field(m.app_name);
    field(m.procid);
    field(m.msgid);
    o.put(' ');
    if (m.sd_count == 0)
    {
        o.put('-');
    }
    for (std::size_t i = 0; i < m.sd_count; ++i)
    {
        const sd_element& e = m.sd[i];
        o.put('[');
        o.put(e.id);
        for (std::size_t p = 0; p < e.count; ++p)
        {
            o.put(' ');
            o.put(e.params[p].name);
            o.put("=\"");
            for (char c : e.params[p].value)
            {
                if (c == '"' || c == '\\' || c == ']')
                {
                    o.put('\\'); // section 6.3.3
                }
                o.put(c);
            }
            o.put('"');
        }
        o.put(']');
    }
    if (o.overflow())
    {
        return status::no_space;
    }
    const std::size_t header_len = o.size();
    if (m.msg.empty() && !m.msg_utf8)
    {
        len = header_len;
        return status::ok;
    }
    // " " + optional BOM must fit for MSG to be present at all.
    const std::size_t prefix = 1 + (m.msg_utf8 ? k_bom.size() : 0);
    if (header_len + prefix > cap)
    {
        len = header_len;
        return status::truncated;
    }
    o.put(' ');
    if (m.msg_utf8)
    {
        o.put(k_bom);
    }
    const std::size_t room = cap - o.size();
    std::size_t n = m.msg.size();
    bool cut = false;
    if (n > room)
    {
        n = room;
        cut = true;
        if (m.msg_utf8)
        {
            // Back up to a character boundary.
            while (n > 0 && (static_cast<unsigned char>(m.msg[n]) & 0xC0U) == 0x80U)
            {
                --n;
            }
        }
    }
    o.put(m.msg.substr(0, n));
    len = o.size();
    return cut ? status::truncated : status::ok;
}

std::size_t octet_count_overhead(std::size_t msg_len) noexcept
{
    std::size_t digits = 1;
    while (msg_len >= 10)
    {
        msg_len /= 10;
        ++digits;
    }
    return digits + 1;
}

status frame_octet_counted(std::string_view msg, char* dst, std::size_t cap,
                           std::size_t& len) noexcept
{
    len = 0;
    if (msg.empty())
    {
        return status::invalid_argument; // MSG-LEN = NONZERO-DIGIT *DIGIT
    }
    const std::size_t total = octet_count_overhead(msg.size()) + msg.size();
    if (total > cap)
    {
        return status::no_space;
    }
    const std::size_t prefix = total - msg.size();
    // memmove first: msg may already sit inside dst (e.g. formatted at dst + prefix).
    std::memmove(dst + prefix, msg.data(), msg.size());
    out_buf o(dst, prefix);
    o.put_uint(msg.size());
    o.put(' ');
    len = total;
    return status::ok;
}

} // namespace clio::syslog
