// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Read-only view of dictionary entries (docs/EVENT_FORMAT.md "Dictionary entries") for
// device-side formatting.
//
// dictionary::linked() covers the `clio_dict` section of the running image through the
// linker-generated __start_clio_dict / __stop_clio_dict symbols, referenced weakly: an image
// without the section (or whose section is not loaded, such as the INFO placement of
// cmake/clio_dict.ld on targets) yields an empty dictionary, and formatting falls back to ids.
//
// Lookups scan linearly (O(entries)); every read is bounds-checked, so a dictionary built from
// untrusted bytes cannot cause out-of-bounds reads. Safe from any context (read-only).

#pragma once

#include "clio/core/types.hpp"
#include "clio/core/wire.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace clio::sinks
{

struct dict_entry
{
    wire::kind k = wire::kind::log;
    std::uint8_t lvl = 0;
    std::uint32_t event_id = 0;
    std::uint16_t module = 0;
    std::uint16_t line = 0;
    std::uint8_t argc = 0;
    std::string_view module_name;
    std::string_view text;
    std::string_view file;
    std::string_view signature;
    std::string_view fields;
};

// Parses one entry starting at `in` (which must begin with the magic). Returns the entry length
// in `consumed`.
[[nodiscard]] status parse_dict_entry(bytes_view in, dict_entry& out,
                                      std::size_t& consumed) noexcept;

class dictionary
{
public:
    constexpr dictionary() noexcept = default;
    constexpr explicit dictionary(bytes_view section) noexcept
        : m_section(section)
    {
    }

    // The dictionary section linked into this image (possibly empty).
    [[nodiscard]] static dictionary linked() noexcept;

    [[nodiscard]] bool empty() const noexcept
    {
        return m_section.size == 0;
    }
    [[nodiscard]] bytes_view section() const noexcept
    {
        return m_section;
    }

    // First entry with this event id (and kind, unless kind is 0). not_found otherwise.
    [[nodiscard]] status find(std::uint32_t event_id, dict_entry& out) const noexcept;
    [[nodiscard]] status find(std::uint32_t event_id, wire::kind k, dict_entry& out) const noexcept;
    // Name of a module from any entry carrying that module id.
    [[nodiscard]] status module_name(std::uint16_t module, std::string_view& out) const noexcept;

    // Calls fn(const dict_entry&) for every well-formed entry; stops early when fn returns false.
    template <class F>
    void for_each(F&& fn) const noexcept
    {
        std::size_t pos = 0;
        while (pos + 4 <= m_section.size)
        {
            const std::uint8_t* p = m_section.data + pos;
            if (p[0] != 'C' || p[1] != 'L' || p[2] != 'D' || p[3] != '1')
            {
                ++pos;
                continue;
            }
            dict_entry e{};
            std::size_t used = 0;
            if (parse_dict_entry({p, m_section.size - pos}, e, used) != status::ok)
            {
                ++pos;
                continue;
            }
            if (!fn(e))
            {
                return;
            }
            pos += used;
        }
    }

private:
    bytes_view m_section{};
};

} // namespace clio::sinks
