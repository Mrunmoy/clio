// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/syslog/parser.hpp"

namespace clio::syslog
{

namespace
{
bool digit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

bool take_digits(std::string_view s, std::size_t& i, std::size_t n, unsigned& v) noexcept
{
    if (i + n > s.size())
    {
        return false;
    }
    v = 0;
    for (std::size_t k = 0; k < n; ++k)
    {
        if (!digit(s[i + k]))
        {
            return false;
        }
        v = v * 10U + static_cast<unsigned>(s[i + k] - '0');
    }
    i += n;
    return true;
}

bool leap(unsigned y) noexcept
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

unsigned days_in_month(unsigned y, unsigned m) noexcept
{
    static constexpr unsigned k_days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && leap(y) ? 29 : k_days[m - 1];
}

std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) noexcept
{
    y -= m <= 2 ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

// Next SP-delimited header token.
bool token(std::string_view s, std::size_t& i, std::string_view& out) noexcept
{
    const std::size_t start = i;
    while (i < s.size() && s[i] != ' ')
    {
        ++i;
    }
    out = s.substr(start, i - start);
    return !out.empty();
}

bool sp(std::string_view s, std::size_t& i) noexcept
{
    if (i < s.size() && s[i] == ' ')
    {
        ++i;
        return true;
    }
    return false;
}

bool header_value(std::string_view tok, std::size_t max, std::string_view& out) noexcept
{
    if (tok == "-")
    {
        out = {};
        return true;
    }
    if (!valid_header_field(tok, max))
    {
        return false;
    }
    out = tok;
    return true;
}

constexpr std::string_view k_bom{"\xEF\xBB\xBF", 3};
} // namespace

status parse_timestamp(std::string_view s, parsed_timestamp& out) noexcept
{
    out = {};
    if (s == "-")
    {
        return status::ok;
    }
    std::size_t i = 0;
    unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (!take_digits(s, i, 4, y) || i >= s.size() || s[i++] != '-' || !take_digits(s, i, 2, mo) ||
        i >= s.size() || s[i++] != '-' || !take_digits(s, i, 2, d) || i >= s.size() ||
        s[i++] != 'T' || !take_digits(s, i, 2, h) || i >= s.size() || s[i++] != ':' ||
        !take_digits(s, i, 2, mi) || i >= s.size() || s[i++] != ':' || !take_digits(s, i, 2, se))
    {
        return status::corrupt;
    }
    // RFC 5424 section 6.2.3: leap seconds MUST NOT be used, so TIME-SECOND is 00-59.
    if (mo < 1 || mo > 12 || d < 1 || d > days_in_month(y, mo) || h > 23 || mi > 59 || se > 59)
    {
        return status::corrupt;
    }
    std::uint32_t micro = 0;
    std::uint8_t digits = 0;
    if (i < s.size() && s[i] == '.')
    {
        ++i;
        while (i < s.size() && digit(s[i]))
        {
            if (digits == 6)
            {
                return status::corrupt; // TIME-SECFRAC = "." 1*6DIGIT
            }
            micro = micro * 10U + static_cast<std::uint32_t>(s[i] - '0');
            ++digits;
            ++i;
        }
        if (digits == 0)
        {
            return status::corrupt;
        }
        for (unsigned k = digits; k < 6; ++k)
        {
            micro *= 10U;
        }
    }
    int offset = 0;
    if (i < s.size() && s[i] == 'Z')
    {
        ++i;
    }
    else if (i < s.size() && (s[i] == '+' || s[i] == '-'))
    {
        const bool neg = s[i] == '-';
        ++i;
        unsigned oh = 0, om = 0;
        if (!take_digits(s, i, 2, oh) || i >= s.size() || s[i++] != ':' ||
            !take_digits(s, i, 2, om) || oh > 23 || om > 59)
        {
            return status::corrupt;
        }
        offset = static_cast<int>(oh * 60 + om) * (neg ? -1 : 1);
    }
    else
    {
        return status::corrupt;
    }
    if (i != s.size())
    {
        return status::corrupt;
    }
    out.present = true;
    out.year = y;
    out.month = mo;
    out.day = d;
    out.hour = h;
    out.minute = mi;
    out.second = se;
    out.microseconds = micro;
    out.frac_digits = digits;
    out.offset_minutes = static_cast<std::int16_t>(offset);
    out.unix_seconds = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + se -
                       static_cast<std::int64_t>(offset) * 60;
    return status::ok;
}

namespace
{
// Validates STRUCTURED-DATA starting at s[i] (section 6.3). Advances i past it.
status parse_sd(std::string_view s, std::size_t& i, std::size_t& elements) noexcept
{
    elements = 0;
    if (i < s.size() && s[i] == '-')
    {
        ++i;
        return status::ok;
    }
    std::string_view ids[64];
    while (i < s.size() && s[i] == '[')
    {
        ++i;
        const std::size_t id_start = i;
        while (i < s.size() && s[i] != ' ' && s[i] != ']')
        {
            ++i;
        }
        const std::string_view id = s.substr(id_start, i - id_start);
        if (!valid_sd_id(id))
        {
            return status::corrupt;
        }
        const std::size_t known = elements < 64 ? elements : 64;
        for (std::size_t k = 0; k < known; ++k)
        {
            if (ids[k] == id)
            {
                return status::corrupt; // section 6.3.2
            }
        }
        if (elements < 64)
        {
            ids[elements] = id;
        }
        else
        {
            return status::corrupt; // more SD elements than this validator tracks
        }
        ++elements;
        while (i < s.size() && s[i] == ' ')
        {
            ++i;
            const std::size_t name_start = i;
            while (i < s.size() && s[i] != '=')
            {
                ++i;
            }
            if (!valid_sd_name(s.substr(name_start, i - name_start)) || i + 1 >= s.size() ||
                s[i + 1] != '"')
            {
                return status::corrupt;
            }
            i += 2;
            const std::size_t value_start = i;
            for (;;)
            {
                if (i >= s.size())
                {
                    return status::corrupt;
                }
                const char c = s[i];
                if (c == '"')
                {
                    break;
                }
                if (c == ']')
                {
                    return status::corrupt; // section 6.3.3: ']' MUST be escaped
                }
                if (c == '\\' && i + 1 < s.size() &&
                    (s[i + 1] == '"' || s[i + 1] == '\\' || s[i + 1] == ']'))
                {
                    i += 2;
                    continue;
                }
                ++i;
            }
            if (!valid_utf8(s.substr(value_start, i - value_start)))
            {
                return status::corrupt;
            }
            ++i; // closing quote
        }
        if (i >= s.size() || s[i] != ']')
        {
            return status::corrupt;
        }
        ++i;
    }
    return elements == 0 ? status::corrupt : status::ok;
}
} // namespace

status parse(std::string_view s, parsed_message& out) noexcept
{
    out = {};
    std::size_t i = 0;
    // PRI (section 6.2.1): "<" 1*3DIGIT ">", 0..191, no leading zeros.
    if (s.empty() || s[0] != '<')
    {
        return status::corrupt;
    }
    i = 1;
    const std::size_t pri_start = i;
    unsigned prival = 0;
    while (i < s.size() && digit(s[i]) && i - pri_start < 4)
    {
        prival = prival * 10U + static_cast<unsigned>(s[i] - '0');
        ++i;
    }
    const std::size_t pri_len = i - pri_start;
    if (pri_len == 0 || pri_len > 3 || i >= s.size() || s[i] != '>' || prival > 191 ||
        (pri_len > 1 && s[pri_start] == '0'))
    {
        return status::corrupt;
    }
    ++i;
    // VERSION (section 6.2.2): NONZERO-DIGIT 0*2DIGIT.
    const std::size_t ver_start = i;
    unsigned version = 0;
    while (i < s.size() && digit(s[i]) && i - ver_start < 4)
    {
        version = version * 10U + static_cast<unsigned>(s[i] - '0');
        ++i;
    }
    if (i == ver_start || i - ver_start > 3 || s[ver_start] == '0' || !sp(s, i))
    {
        return status::corrupt;
    }
    std::string_view tok;
    if (!token(s, i, tok))
    {
        return status::corrupt;
    }
    out.timestamp = tok;
    if (parse_timestamp(tok, out.ts) != status::ok || !sp(s, i))
    {
        return status::corrupt;
    }
    std::string_view* fields[4] = {&out.hostname, &out.app_name, &out.procid, &out.msgid};
    const std::size_t limits[4] = {k_max_hostname, k_max_app_name, k_max_procid, k_max_msgid};
    for (std::size_t f = 0; f < 4; ++f)
    {
        if (!token(s, i, tok) || !header_value(tok, limits[f], *fields[f]) || !sp(s, i))
        {
            return status::corrupt;
        }
    }
    const std::size_t sd_start = i;
    if (parse_sd(s, i, out.sd_elements) != status::ok)
    {
        return status::corrupt;
    }
    out.structured_data =
        out.sd_elements == 0 ? std::string_view{} : s.substr(sd_start, i - sd_start);
    if (i < s.size())
    {
        if (!sp(s, i))
        {
            return status::corrupt; // e.g. "]SP[" handled above; anything glued to SD is bad
        }
        out.has_msg = true;
        std::string_view msg = s.substr(i);
        if (msg.substr(0, 3) == k_bom)
        {
            msg.remove_prefix(3);
            out.msg_bom = true;
            if (!valid_utf8(msg))
            {
                return status::corrupt; // section 6.4
            }
        }
        out.msg = msg;
    }
    out.prival = static_cast<std::uint8_t>(prival);
    out.facility = static_cast<std::uint8_t>(prival / 8U);
    out.severity = static_cast<std::uint8_t>(prival % 8U);
    out.version = static_cast<std::uint16_t>(version);
    return version == k_version ? status::ok : status::unsupported;
}

status unescape_param_value(std::string_view raw, char* dst, std::size_t cap,
                            std::size_t& len) noexcept
{
    len = 0;
    for (std::size_t i = 0; i < raw.size(); ++i)
    {
        char c = raw[i];
        if (c == '\\' && i + 1 < raw.size() &&
            (raw[i + 1] == '"' || raw[i + 1] == '\\' || raw[i + 1] == ']'))
        {
            c = raw[++i];
        }
        if (len >= cap)
        {
            return status::no_space;
        }
        dst[len++] = c;
    }
    return status::ok;
}

status parse_octet_counted(std::string_view stream, std::string_view& msg, std::size_t& consumed,
                           std::size_t max_len) noexcept
{
    consumed = 0;
    std::size_t i = 0;
    std::size_t n = 0;
    while (i < stream.size() && digit(stream[i]))
    {
        if (i == 0 && stream[i] == '0')
        {
            return status::corrupt; // MSG-LEN = NONZERO-DIGIT *DIGIT
        }
        const std::size_t d = static_cast<std::size_t>(stream[i] - '0');
        if (d > max_len || n > (max_len - d) / 10U)
        {
            return status::corrupt;
        }
        n = n * 10U + d;
        ++i;
    }
    if (i == stream.size())
    {
        return status::would_block;
    }
    if (i == 0 || stream[i] != ' ')
    {
        return status::corrupt;
    }
    ++i;
    if (stream.size() - i < n)
    {
        return status::would_block;
    }
    msg = stream.substr(i, n);
    consumed = i + n;
    return status::ok;
}

} // namespace clio::syslog
