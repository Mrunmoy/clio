// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/distributed/w3c.hpp"

namespace clio::distributed
{

namespace
{

constexpr char k_hex[] = "0123456789abcdef";

int hex_value(char c) noexcept
{
    if (c >= '0' && c <= '9')
    {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f')
    {
        return c - 'a' + 10;
    }
    return -1; // uppercase is not HEXDIGLC (3.2.2)
}

bool parse_hex(std::string_view s, std::uint8_t* out, std::size_t n) noexcept
{
    if (s.size() != 2 * n)
    {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i)
    {
        const int hi = hex_value(s[2 * i]);
        const int lo = hex_value(s[2 * i + 1]);
        if (hi < 0 || lo < 0)
        {
            return false;
        }
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

void put_hex(char* out, const std::uint8_t* b, std::size_t n) noexcept
{
    for (std::size_t i = 0; i < n; ++i)
    {
        out[2 * i] = k_hex[b[i] >> 4U];
        out[2 * i + 1] = k_hex[b[i] & 0x0FU];
    }
}

bool is_lcalpha(char c) noexcept
{
    return c >= 'a' && c <= 'z';
}
bool is_digit(char c) noexcept
{
    return c >= '0' && c <= '9';
}
bool is_key_char(char c) noexcept
{
    return is_lcalpha(c) || is_digit(c) || c == '_' || c == '-' || c == '*' || c == '/';
}
bool is_nblk(char c) noexcept
{
    const auto u = static_cast<unsigned char>(c);
    return (u >= 0x21 && u <= 0x2B) || (u >= 0x2D && u <= 0x3C) || (u >= 0x3E && u <= 0x7E);
}
bool is_ows(char c) noexcept
{
    return c == ' ' || c == '\t';
}

std::string_view trim(std::string_view s) noexcept
{
    while (!s.empty() && is_ows(s.front()))
    {
        s.remove_prefix(1);
    }
    while (!s.empty() && is_ows(s.back()))
    {
        s.remove_suffix(1);
    }
    return s;
}

} // namespace

status parse_traceparent(std::string_view text, traceparent& out) noexcept
{
    // 3.2.4: the version prefix must be 2 hex characters followed by '-'.
    if (text.size() < 3 || text[2] != '-')
    {
        return status::invalid_argument;
    }
    std::uint8_t version = 0;
    if (!parse_hex(text.substr(0, 2), &version, 1) || version == 0xFF)
    {
        return status::invalid_argument;
    }
    if (version == 0 ? text.size() != k_traceparent_len : text.size() < k_traceparent_len)
    {
        return status::invalid_argument;
    }
    if (text[35] != '-' || text[52] != '-')
    {
        return status::invalid_argument;
    }
    if (text.size() > k_traceparent_len && text[k_traceparent_len] != '-')
    {
        return status::invalid_argument;
    }
    traceparent tp;
    tp.version = version;
    std::uint8_t flags = 0;
    if (!parse_hex(text.substr(3, 32), tp.trace.bytes, 16) ||
        !parse_hex(text.substr(36, 16), tp.parent.bytes, 8) ||
        !parse_hex(text.substr(53, 2), &flags, 1))
    {
        return status::invalid_argument;
    }
    if (!tp.trace.valid() || !tp.parent.valid())
    {
        return status::invalid_argument;
    }
    tp.flags = static_cast<std::uint8_t>(flags & k_known_flags);
    out = tp;
    return status::ok;
}

std::size_t format_traceparent(const span_context& ctx, char* out, std::size_t cap) noexcept
{
    if (out == nullptr || cap < k_traceparent_len + 1 || !ctx.valid())
    {
        return 0;
    }
    out[0] = '0';
    out[1] = '0';
    out[2] = '-';
    put_hex(out + 3, ctx.trace.bytes, 16);
    out[35] = '-';
    put_hex(out + 36, ctx.span.bytes, 8);
    out[52] = '-';
    const auto flags = static_cast<std::uint8_t>(ctx.flags & k_known_flags);
    put_hex(out + 53, &flags, 1);
    out[55] = '\0';
    return k_traceparent_len;
}

span_context to_remote_context(const traceparent& tp) noexcept
{
    span_context c;
    c.trace = tp.trace;
    c.span = tp.parent;
    c.flags = tp.flags;
    c.remote = true;
    return c;
}

// ---------------------------------------------------------------------------------------------

bool tracestate::valid_key(std::string_view k) noexcept
{
    const std::size_t at = k.find('@');
    if (at == std::string_view::npos)
    {
        // simple-key = lcalpha 0*255( lcalpha / DIGIT / "_" / "-"/ "*" / "/" )
        if (k.empty() || k.size() > 256 || !is_lcalpha(k[0]))
        {
            return false;
        }
        for (char c : k)
        {
            if (!is_key_char(c))
            {
                return false;
            }
        }
        return true;
    }
    // multi-tenant-key = tenant-id "@" system-id
    const std::string_view tenant = k.substr(0, at);
    const std::string_view system = k.substr(at + 1);
    if (tenant.empty() || tenant.size() > 241 || !(is_lcalpha(tenant[0]) || is_digit(tenant[0])))
    {
        return false;
    }
    if (system.empty() || system.size() > 14 || !is_lcalpha(system[0]))
    {
        return false;
    }
    for (char c : tenant)
    {
        if (!is_key_char(c))
        {
            return false;
        }
    }
    for (char c : system)
    {
        if (!is_key_char(c))
        {
            return false;
        }
    }
    return true;
}

bool tracestate::valid_value(std::string_view v) noexcept
{
    // value = 0*255(chr) nblk-chr ; chr = %x20 / nblk-chr
    if (v.empty() || v.size() > 256 || !is_nblk(v.back()))
    {
        return false;
    }
    for (char c : v)
    {
        if (c != ' ' && !is_nblk(c))
        {
            return false;
        }
    }
    return true;
}

std::string_view tracestate::key(std::size_t i) const noexcept
{
    if (i >= m_count)
    {
        return {};
    }
    return {m_buf + m_members[i].offset, m_members[i].key_len};
}

std::string_view tracestate::value(std::size_t i) const noexcept
{
    if (i >= m_count)
    {
        return {};
    }
    const member& m = m_members[i];
    return {m_buf + m.offset + m.key_len, m.value_len};
}

std::size_t tracestate::find(std::string_view k) const noexcept
{
    for (std::size_t i = 0; i < m_count; ++i)
    {
        if (key(i) == k)
        {
            return i;
        }
    }
    return k_max_members;
}

bool tracestate::get(std::string_view k, std::string_view& v) const noexcept
{
    const std::size_t i = find(k);
    if (i == k_max_members)
    {
        return false;
    }
    v = value(i);
    return true;
}

// Stores members in order, dropping members per 3.3.1.5 until the rest fits k_max_bytes:
// members longer than k_long_member first (from the end), then from the end.
status tracestate::store(const std::string_view* keys, const std::string_view* values,
                         std::size_t n, bool& truncated, bool protect_first) noexcept
{
    bool keep[k_max_members];
    std::size_t total = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        keep[i] = true;
        total += keys[i].size() + values[i].size();
    }
    const std::size_t stop = protect_first ? 1U : 0U;
    for (std::size_t pass = 0; pass < 2 && total > k_max_bytes; ++pass)
    {
        for (std::size_t j = n; j > stop && total > k_max_bytes; --j)
        {
            const std::size_t i = j - 1;
            const std::size_t len = keys[i].size() + 1 + values[i].size();
            if (keep[i] && (pass == 1 || len > k_long_member))
            {
                keep[i] = false;
                total -= keys[i].size() + values[i].size();
                truncated = true;
            }
        }
    }
    m_count = 0;
    m_used = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        if (!keep[i])
        {
            continue;
        }
        member& m = m_members[m_count];
        m.offset = m_used;
        m.key_len = static_cast<std::uint16_t>(keys[i].size());
        m.value_len = static_cast<std::uint16_t>(values[i].size());
        for (char c : keys[i])
        {
            m_buf[m_used++] = c;
        }
        for (char c : values[i])
        {
            m_buf[m_used++] = c;
        }
        ++m_count;
    }
    return truncated ? status::truncated : status::ok;
}

status tracestate::parse(std::string_view text) noexcept
{
    return parse(&text, 1);
}

status tracestate::parse(const std::string_view* fields, std::size_t count) noexcept
{
    clear();
    std::string_view keys[k_max_members];
    std::string_view values[k_max_members];
    std::size_t n = 0;
    for (std::size_t f = 0; f < count; ++f)
    {
        std::string_view rest = fields[f];
        for (;;)
        {
            const std::size_t comma = rest.find(',');
            const std::string_view item = trim(rest.substr(0, comma));
            if (!item.empty())
            {
                const std::size_t eq = item.find('=');
                if (eq == std::string_view::npos || n == k_max_members)
                {
                    return status::invalid_argument;
                }
                const std::string_view k = item.substr(0, eq);
                const std::string_view v = item.substr(eq + 1);
                if (!valid_key(k) || !valid_value(v))
                {
                    return status::invalid_argument;
                }
                for (std::size_t i = 0; i < n; ++i)
                {
                    if (keys[i] == k)
                    {
                        return status::invalid_argument; // 3.3.1.4: one entry per key
                    }
                }
                keys[n] = k;
                values[n] = v;
                ++n;
            }
            if (comma == std::string_view::npos)
            {
                break;
            }
            rest.remove_prefix(comma + 1);
        }
    }
    bool truncated = false;
    return store(keys, values, n, truncated);
}

status tracestate::set(std::string_view k, std::string_view v) noexcept
{
    if (!valid_key(k) || !valid_value(v))
    {
        return status::invalid_argument;
    }
    if (k.size() + v.size() > k_max_bytes)
    {
        return status::no_space;
    }
    // Build the new order on a copy of the current contents: new member first, then the others
    // in their existing order (3.5), at most k_max_members.
    char copy[k_max_bytes];
    for (std::size_t i = 0; i < m_used; ++i)
    {
        copy[i] = m_buf[i];
    }
    std::string_view keys[k_max_members];
    std::string_view values[k_max_members];
    keys[0] = k;
    values[0] = v;
    std::size_t n = 1;
    bool truncated = false;
    for (std::size_t i = 0; i < m_count; ++i)
    {
        const member& m = m_members[i];
        const std::string_view ok{copy + m.offset, m.key_len};
        if (ok == k)
        {
            continue;
        }
        if (n == k_max_members)
        {
            truncated = true; // list full: drop from the end
            break;
        }
        keys[n] = ok;
        values[n] = {copy + m.offset + m.key_len, m.value_len};
        ++n;
    }
    // `k` and `v` may point into m_buf; copy them before store() overwrites it.
    char nk[256 + 256];
    for (std::size_t i = 0; i < k.size(); ++i)
    {
        nk[i] = k[i];
    }
    for (std::size_t i = 0; i < v.size(); ++i)
    {
        nk[k.size() + i] = v[i];
    }
    keys[0] = {nk, k.size()};
    values[0] = {nk + k.size(), v.size()};
    const status st = store(keys, values, n, truncated, true);
    if (find({nk, k.size()}) == k_max_members)
    {
        return status::no_space;
    }
    return st;
}

status tracestate::erase(std::string_view k) noexcept
{
    const std::size_t idx = find(k);
    if (idx == k_max_members)
    {
        return status::not_found;
    }
    const member gone = m_members[idx];
    const std::uint16_t len = static_cast<std::uint16_t>(gone.key_len + gone.value_len);
    for (std::size_t i = gone.offset; i + len < m_used; ++i)
    {
        m_buf[i] = m_buf[i + len];
    }
    m_used = static_cast<std::uint16_t>(m_used - len);
    for (std::size_t i = idx; i + 1 < m_count; ++i)
    {
        m_members[i] = m_members[i + 1];
        if (m_members[i].offset > gone.offset)
        {
            m_members[i].offset = static_cast<std::uint16_t>(m_members[i].offset - len);
        }
    }
    --m_count;
    for (std::size_t i = 0; i < idx; ++i)
    {
        if (m_members[i].offset > gone.offset)
        {
            m_members[i].offset = static_cast<std::uint16_t>(m_members[i].offset - len);
        }
    }
    return status::ok;
}

std::size_t tracestate::format(char* out, std::size_t cap, std::size_t limit) const noexcept
{
    if (out == nullptr || cap == 0)
    {
        return 0;
    }
    const std::size_t max_len = limit < cap - 1 ? limit : cap - 1;
    bool keep[k_max_members];
    std::size_t total = 0;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < m_count; ++i)
    {
        keep[i] = true;
        total += m_members[i].key_len + 1U + m_members[i].value_len;
        ++kept;
    }
    auto length = [&] { return kept == 0 ? std::size_t{0} : total + (kept - 1); };
    for (std::size_t pass = 0; pass < 2 && length() > max_len; ++pass)
    {
        for (std::size_t j = m_count; j > 0 && length() > max_len; --j)
        {
            const std::size_t i = j - 1;
            const std::size_t len = m_members[i].key_len + 1U + m_members[i].value_len;
            if (keep[i] && (pass == 1 || len > k_long_member))
            {
                keep[i] = false;
                total -= len;
                --kept;
            }
        }
    }
    std::size_t p = 0;
    for (std::size_t i = 0; i < m_count; ++i)
    {
        if (!keep[i])
        {
            continue;
        }
        if (p != 0)
        {
            out[p++] = ',';
        }
        for (char c : key(i))
        {
            out[p++] = c;
        }
        out[p++] = '=';
        for (char c : value(i))
        {
            out[p++] = c;
        }
    }
    out[p] = '\0';
    return p;
}

// ---------------------------------------------------------------------------------------------

status inject(const carrier& c, const span_context& ctx, const tracestate* ts) noexcept
{
    if (c.set == nullptr)
    {
        return status::unsupported;
    }
    char tp[k_traceparent_len + 1];
    if (format_traceparent(ctx, tp, sizeof tp) == 0)
    {
        return status::invalid_argument;
    }
    status st = c.set(c.ctx, k_traceparent_key, {tp, k_traceparent_len});
    if (st != status::ok || ts == nullptr || ts->size() == 0)
    {
        return st;
    }
    char buf[tracestate::k_max_bytes + tracestate::k_max_members * 2 + 1];
    const std::size_t n = ts->format(buf, sizeof buf, sizeof buf - 1);
    return c.set(c.ctx, k_tracestate_key, {buf, n});
}

status extract(const carrier& c, span_context& out, tracestate* ts) noexcept
{
    if (ts != nullptr)
    {
        ts->clear();
    }
    if (c.get == nullptr)
    {
        return status::unsupported;
    }
    // Higher versions may be longer than 55 characters (3.2.4); 256 bounds what we accept.
    char tp[256];
    std::size_t len = 0;
    status st = c.get(c.ctx, k_traceparent_key, tp, sizeof tp, len);
    if (st == status::not_found)
    {
        return status::not_found;
    }
    if (st != status::ok)
    {
        return status::invalid_argument;
    }
    traceparent parsed;
    st = parse_traceparent({tp, len}, parsed);
    if (st != status::ok)
    {
        return status::invalid_argument;
    }
    out = to_remote_context(parsed);
    if (ts != nullptr)
    {
        // The wire form also carries commas and optional whitespace.
        char buf[tracestate::k_max_bytes * 2];
        if (c.get(c.ctx, k_tracestate_key, buf, sizeof buf, len) == status::ok)
        {
            if (!::clio::ok(ts->parse({buf, len})))
            {
                ts->clear();
            }
        }
    }
    return status::ok;
}

} // namespace clio::distributed
