// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/sinks/dictionary.hpp"

#include "clio/core/descriptor.hpp"

// Linker-generated bounds of the dictionary section. Weak: absent when no call site exists or the
// section is not allocated.
extern "C"
{
    extern const std::uint8_t __start_clio_dict[] __attribute__((weak, visibility("hidden")));
    extern const std::uint8_t __stop_clio_dict[] __attribute__((weak, visibility("hidden")));
}

namespace clio::sinks
{

namespace
{
bool take_string(const std::uint8_t* base, std::size_t end, std::size_t& pos,
                 std::string_view& out) noexcept
{
    const std::size_t start = pos;
    while (pos < end && base[pos] != 0)
    {
        ++pos;
    }
    if (pos >= end)
    {
        return false;
    }
    out = std::string_view(reinterpret_cast<const char*>(base + start), pos - start);
    ++pos;
    return true;
}
} // namespace

status parse_dict_entry(bytes_view in, dict_entry& out, std::size_t& consumed) noexcept
{
    if (in.data == nullptr || in.size < detail::k_desc_fixed)
    {
        return status::corrupt;
    }
    const std::uint8_t* p = in.data;
    if (p[0] != 'C' || p[1] != 'L' || p[2] != 'D' || p[3] != '1')
    {
        return status::corrupt;
    }
    const std::size_t len = static_cast<std::size_t>(p[4]) | (static_cast<std::size_t>(p[5]) << 8U);
    if (len < detail::k_desc_fixed + 5 || len > in.size)
    {
        return status::corrupt;
    }
    const std::uint8_t k = p[6];
    if (k < static_cast<std::uint8_t>(wire::kind::log) ||
        k > static_cast<std::uint8_t>(wire::kind::profile))
    {
        return status::corrupt;
    }
    dict_entry e{};
    e.k = static_cast<wire::kind>(k);
    e.lvl = p[7];
    e.event_id = static_cast<std::uint32_t>(p[8]) | (static_cast<std::uint32_t>(p[9]) << 8U) |
                 (static_cast<std::uint32_t>(p[10]) << 16U) |
                 (static_cast<std::uint32_t>(p[11]) << 24U);
    e.module = static_cast<std::uint16_t>(p[12] | (p[13] << 8U));
    e.line = static_cast<std::uint16_t>(p[14] | (p[15] << 8U));
    e.argc = p[16];
    std::size_t pos = detail::k_desc_fixed;
    if (!take_string(p, len, pos, e.module_name) || !take_string(p, len, pos, e.text) ||
        !take_string(p, len, pos, e.file) || !take_string(p, len, pos, e.signature) ||
        !take_string(p, len, pos, e.fields))
    {
        return status::corrupt;
    }
    if (pos != len || e.signature.size() != e.argc)
    {
        return status::corrupt;
    }
    out = e;
    consumed = len;
    return status::ok;
}

dictionary dictionary::linked() noexcept
{
    const std::uint8_t* b = __start_clio_dict;
    const std::uint8_t* e = __stop_clio_dict;
    if (b == nullptr || e == nullptr || e <= b)
    {
        return dictionary{};
    }
    return dictionary(bytes_view{b, static_cast<std::size_t>(e - b)});
}

status dictionary::find(std::uint32_t event_id, dict_entry& out) const noexcept
{
    status st = status::not_found;
    for_each(
        [&](const dict_entry& e) noexcept
        {
            if (e.event_id == event_id)
            {
                out = e;
                st = status::ok;
                return false;
            }
            return true;
        });
    return st;
}

status dictionary::find(std::uint32_t event_id, wire::kind k, dict_entry& out) const noexcept
{
    status st = status::not_found;
    for_each(
        [&](const dict_entry& e) noexcept
        {
            if (e.event_id == event_id && e.k == k)
            {
                out = e;
                st = status::ok;
                return false;
            }
            return true;
        });
    return st;
}

status dictionary::module_name(std::uint16_t module, std::string_view& out) const noexcept
{
    status st = status::not_found;
    for_each(
        [&](const dict_entry& e) noexcept
        {
            if (e.module == module)
            {
                out = e.module_name;
                st = status::ok;
                return false;
            }
            return true;
        });
    return st;
}

} // namespace clio::sinks
