// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/sinks/text_format.hpp"

#include "clio/sinks/text_sink.hpp"

namespace clio::sinks
{

namespace
{
constexpr char k_digits[] = "0123456789abcdef";

bool is_nan(double v) noexcept
{
    return v != v;
}
} // namespace

void text_buffer::put_u64(std::uint64_t v, unsigned base, unsigned min_digits) noexcept
{
    char tmp[64];
    unsigned n = 0;
    do
    {
        tmp[n++] = k_digits[v % base];
        v /= base;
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

void text_buffer::put_i64(std::int64_t v) noexcept
{
    if (v < 0)
    {
        put('-');
        put_u64(~static_cast<std::uint64_t>(v) + 1U);
    }
    else
    {
        put_u64(static_cast<std::uint64_t>(v));
    }
}

void text_buffer::put_f64(double v) noexcept
{
    if (is_nan(v))
    {
        put("nan");
        return;
    }
    if (v < 0)
    {
        put('-');
        v = -v;
    }
    if (v > 1.7976931348623157e308)
    {
        put("inf");
        return;
    }
    int exp10 = 0;
    if (v >= 1e15)
    {
        while (v >= 10.0 && exp10 < 400)
        {
            v /= 10.0;
            ++exp10;
        }
    }
    else if (v != 0.0 && v < 1e-4)
    {
        while (v < 1.0 && exp10 > -400)
        {
            v *= 10.0;
            --exp10;
        }
    }
    auto ip = static_cast<std::uint64_t>(v);
    auto frac = static_cast<std::uint64_t>((v - static_cast<double>(ip)) * 1e6 + 0.5);
    if (frac >= 1000000U)
    {
        ++ip;
        frac -= 1000000U;
    }
    if (exp10 != 0 && ip >= 10)
    {
        // Rounding carried the mantissa to 10.
        ip = 1;
        frac = 0;
        ++exp10;
    }
    put_u64(ip);
    if (frac != 0)
    {
        unsigned digits = 6;
        while (frac % 10 == 0)
        {
            frac /= 10;
            --digits;
        }
        put('.');
        put_u64(frac, 10, digits);
    }
    if (exp10 != 0)
    {
        put('e');
        put_i64(exp10);
    }
}

void text_buffer::put_escaped(std::string_view s) noexcept
{
    for (char c : s)
    {
        const auto u = static_cast<unsigned char>(c);
        if (c == '\n')
        {
            put("\\n");
        }
        else if (c == '\r')
        {
            put("\\r");
        }
        else if (c == '\t')
        {
            put("\\t");
        }
        else if (u < 0x20U || u == 0x7FU)
        {
            put("\\x");
            put_u64(u, 16, 2);
        }
        else
        {
            put(c);
        }
    }
}

void put_arg(text_buffer& out, const wire::arg_value& a, bool hex) noexcept
{
    switch (a.t)
    {
        case wire::tag::boolean: out.put(a.u != 0 ? "true" : "false"); break;
        case wire::tag::uint:
            if (hex)
            {
                out.put("0x");
                out.put_u64(a.u, 16);
            }
            else
            {
                out.put_u64(a.u);
            }
            break;
        case wire::tag::sint:
        case wire::tag::enumeration:
            if (hex)
            {
                out.put("0x");
                out.put_u64(static_cast<std::uint64_t>(a.s), 16);
            }
            else
            {
                out.put_i64(a.s);
            }
            break;
        case wire::tag::f32:
        case wire::tag::f64: out.put_f64(a.f); break;
        case wire::tag::str:
            out.put_escaped(std::string_view(reinterpret_cast<const char*>(a.b.data), a.b.size));
            break;
        case wire::tag::bytes:
            for (std::size_t i = 0; i < a.b.size; ++i)
            {
                out.put_u64(a.b.data[i], 16, 2);
            }
            break;
        case wire::tag::pointer:
            out.put("0x");
            out.put_u64(a.u, 16);
            break;
        case wire::tag::character:
        {
            const char c = static_cast<char>(a.u);
            out.put_escaped(std::string_view(&c, 1));
            break;
        }
        default: out.put('?'); break;
    }
}

status format_args(std::string_view fmt, bytes_view args, std::uint8_t argc,
                   text_buffer& out) noexcept
{
    wire::reader r(args.data, args.size);
    std::uint8_t used = 0;
    bool fault = false;
    std::size_t i = 0;
    while (i < fmt.size())
    {
        const char c = fmt[i];
        if (c == '{' && i + 1 < fmt.size() && fmt[i + 1] == '{')
        {
            out.put('{');
            i += 2;
            continue;
        }
        if (c == '}' && i + 1 < fmt.size() && fmt[i + 1] == '}')
        {
            out.put('}');
            i += 2;
            continue;
        }
        if (c != '{')
        {
            out.put(c);
            ++i;
            continue;
        }
        const std::size_t close = fmt.find('}', i + 1);
        if (close == std::string_view::npos)
        {
            out.put(fmt.substr(i));
            break;
        }
        const std::string_view spec = fmt.substr(i + 1, close - i - 1);
        const bool hex = spec == ":x" || spec == ":X" || spec == ":#x";
        i = close + 1;
        wire::arg_value a{};
        if (used < argc && !fault && wire::read_arg(r, a) == status::ok)
        {
            ++used;
            put_arg(out, a, hex);
        }
        else
        {
            fault = fault || used < argc;
            out.put("{?}");
        }
    }
    bool first = true;
    while (used < argc && !fault)
    {
        wire::arg_value a{};
        if (wire::read_arg(r, a) != status::ok)
        {
            fault = true;
            break;
        }
        out.put(first ? " [" : ", ");
        first = false;
        put_arg(out, a);
        ++used;
    }
    if (!first)
    {
        out.put(']');
    }
    return fault ? status::corrupt : status::ok;
}

const char* kind_name(wire::kind k) noexcept
{
    switch (k)
    {
        case wire::kind::log: return "log";
        case wire::kind::event: return "event";
        case wire::kind::text: return "text";
        case wire::kind::trace: return "trace";
        case wire::kind::metric: return "metric";
        case wire::kind::loss: return "loss";
        case wire::kind::session: return "session";
        case wire::kind::crash: return "crash";
        case wire::kind::profile: return "profile";
    }
    return "unknown";
}

const char* loss_counter_name(std::uint64_t id) noexcept
{
    switch (id)
    {
        case 1: return "ring_no_space";
        case 2: return "ring_too_large";
        case 3: return "logger_dropped";
        case 4: return "truncated";
        case 5: return "sink_dropped";
        case 6: return "sink_failed";
        case 7: return "aborted";
        case 8: return "abandoned";
        default: return nullptr;
    }
}

namespace
{
status render_event(const dict_entry& e, const wire::parsed_record& rec, text_buffer& out) noexcept
{
    out.put(e.text);
    wire::reader r(rec.args.data, rec.args.size);
    std::string_view fields = e.fields;
    for (std::uint8_t n = 0; n < rec.h.argc; ++n)
    {
        wire::arg_value a{};
        if (wire::read_arg(r, a) != status::ok)
        {
            return status::corrupt;
        }
        const std::size_t comma = fields.find(',');
        std::string_view name = fields.substr(0, comma);
        fields = comma == std::string_view::npos ? std::string_view{} : fields.substr(comma + 1);
        while (!name.empty() && name.front() == ' ')
        {
            name.remove_prefix(1);
        }
        while (!name.empty() && name.back() == ' ')
        {
            name.remove_suffix(1);
        }
        out.put(' ');
        if (!name.empty())
        {
            out.put(name);
            out.put('=');
        }
        put_arg(out, a);
    }
    return status::ok;
}

status render_loss(const wire::parsed_record& rec, text_buffer& out) noexcept
{
    out.put("loss");
    wire::reader r(rec.args.data, rec.args.size);
    for (std::uint8_t n = 0; n + 1 < rec.h.argc; n = static_cast<std::uint8_t>(n + 2U))
    {
        wire::arg_value id{};
        wire::arg_value v{};
        if (wire::read_arg(r, id) != status::ok || wire::read_arg(r, v) != status::ok)
        {
            return status::corrupt;
        }
        out.put(' ');
        const char* name = loss_counter_name(id.u);
        if (name != nullptr)
        {
            out.put(name);
        }
        else
        {
            out.put("counter");
            out.put_u64(id.u);
        }
        out.put('=');
        put_arg(out, v);
    }
    return status::ok;
}
} // namespace

status format_record(const wire::parsed_record& rec, const dictionary& dict,
                     const format_options& opt, text_buffer& out) noexcept
{
    if (opt.newline)
    {
        out.reserve_tail(1);
    }
    if (opt.timestamp && (rec.h.flags & wire::f_timestamp) != 0)
    {
        out.put('[');
        out.put_u64(rec.opt.timestamp);
        out.put("@d");
        out.put_u64(rec.opt.clock_domain);
        out.put("] ");
    }
    if (opt.sequence)
    {
        out.put('#');
        out.put_u64(rec.h.sequence);
        out.put(' ');
    }
    if (opt.level && kind_has_severity(rec.h.k))
    {
        out.put(rec.h.lvl <= CLIO_LEVEL_EMERGENCY ? to_string(static_cast<level>(rec.h.lvl))
                                                  : "LEVEL?");
        out.put(' ');
    }
    dict_entry e{};
    const bool have_entry =
        rec.h.event_id != 0 && dict.find(rec.h.event_id, rec.h.k, e) == status::ok;
    if (opt.module && rec.h.module != 0)
    {
        std::string_view name;
        if (have_entry)
        {
            name = e.module_name;
        }
        else if (dict.module_name(rec.h.module, name) != status::ok)
        {
            name = {};
        }
        if (!name.empty())
        {
            out.put(name);
        }
        else
        {
            out.put("module#0x");
            out.put_u64(rec.h.module, 16, 4);
        }
        out.put(": ");
    }
    status st = status::ok;
    if (rec.h.k == wire::kind::text)
    {
        wire::reader r(rec.args.data, rec.args.size);
        for (std::uint8_t n = 0; n < rec.h.argc; ++n)
        {
            wire::arg_value a{};
            if (wire::read_arg(r, a) != status::ok)
            {
                st = status::corrupt;
                break;
            }
            if (a.t == wire::tag::str)
            {
                std::string_view s(reinterpret_cast<const char*>(a.b.data), a.b.size);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
                {
                    s.remove_suffix(1);
                }
                out.put_escaped(s);
            }
            else
            {
                put_arg(out, a);
            }
        }
    }
    else if (rec.h.k == wire::kind::loss)
    {
        st = render_loss(rec, out);
    }
    else if (have_entry && rec.h.k == wire::kind::log)
    {
        st = format_args(e.text, rec.args, rec.h.argc, out);
    }
    else if (have_entry && rec.h.k == wire::kind::event)
    {
        st = render_event(e, rec, out);
    }
    else
    {
        if (have_entry)
        {
            out.put(kind_name(rec.h.k));
            out.put(' ');
            out.put(e.text);
        }
        else
        {
            out.put(kind_name(rec.h.k));
            out.put(" 0x");
            out.put_u64(rec.h.event_id, 16, 8);
        }
        st = format_args({}, rec.args, rec.h.argc, out);
    }
    if ((rec.h.flags & wire::f_truncated) != 0)
    {
        out.put(" [truncated]");
    }
    if (opt.newline)
    {
        out.release_tail(1);
        out.put('\n');
    }
    if (st != status::ok)
    {
        return st;
    }
    return out.truncated() ? status::truncated : status::ok;
}

status text_sink::init(const text_writer& w, char* buffer, std::size_t size, const dictionary* dict,
                       const format_options& opt) noexcept
{
    if (w.write == nullptr || buffer == nullptr || size < 2)
    {
        return status::invalid_argument;
    }
    m_writer = w;
    m_buf = buffer;
    m_size = size;
    m_dict = dict != nullptr ? *dict : dictionary::linked();
    m_opt = opt;
    return status::ok;
}

status text_sink::consume(const wire::parsed_record& rec, bytes_view) noexcept
{
    if (m_buf == nullptr)
    {
        return status::detached;
    }
    text_buffer out(m_buf, m_size);
    const status fmt = format_record(rec, m_dict, m_opt, out);
    if (fmt == status::corrupt)
    {
        return fmt;
    }
    const status wr = m_writer.write(m_writer.ctx, m_buf, out.size());
    if (wr != status::ok)
    {
        return wr;
    }
    return fmt;
}

} // namespace clio::sinks
