// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Compile-time event descriptors (dictionary entries).
//
// Every enabled call site produces one descriptor in the CLIO_DICT_SECTION section. Descriptors
// are byte strings with an explicit layout (docs/EVENT_FORMAT.md section "Dictionary"), so host
// tools can extract them from any ELF without knowing compiler object layouts. Disabled call
// sites produce no descriptor because the preprocessor removes them.

#pragma once

#include "clio/core/fixed_string.hpp"
#include "clio/core/hash.hpp"
#include "clio/core/pp.hpp"
#include "clio/core/types.hpp"
#include "clio/core/wire.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace clio::detail
{

template <class... T>
struct type_list
{
};

// Declared only: used in decltype to capture call-site argument types without evaluation.
template <class... A>
type_list<std::remove_cvref_t<A>...> signature(const A&...) noexcept;

template <class T>
constexpr char sig_char() noexcept
{
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<U, bool>)
    {
        return 'b';
    }
    else if constexpr (std::is_same_v<U, char>)
    {
        return 'c';
    }
    else if constexpr (std::is_enum_v<U>)
    {
        return 'e';
    }
    else if constexpr (std::is_integral_v<U> && std::is_unsigned_v<U>)
    {
        return 'u';
    }
    else if constexpr (std::is_integral_v<U>)
    {
        return 'i';
    }
    else if constexpr (std::is_same_v<U, float>)
    {
        static_assert(CLIO_ENABLE_FLOAT_ARGS, "floating-point arguments are disabled");
        return 'f';
    }
    else if constexpr (std::is_same_v<U, double>)
    {
        static_assert(CLIO_ENABLE_FLOAT_ARGS, "floating-point arguments are disabled");
        return 'd';
    }
    else if constexpr (std::is_same_v<U, const char*> || std::is_same_v<U, char*> ||
                       std::is_same_v<U, std::string_view> ||
                       (std::is_array_v<U> && std::is_same_v<std::remove_extent_t<U>, char>) ||
                       (std::is_array_v<U> && std::is_same_v<std::remove_extent_t<U>, const char>))
    {
        return 's';
    }
    else if constexpr (std::is_same_v<U, ::clio::bytes_arg>)
    {
        return 'B';
    }
    else if constexpr (std::is_pointer_v<U>)
    {
        return 'p';
    }
    else
    {
        static_assert(sizeof(U) == 0, "unsupported Clio argument type");
        return '?';
    }
}

template <class List>
struct sig_string;

template <class... T>
struct sig_string<type_list<T...>>
{
    static constexpr std::size_t count = sizeof...(T);
    static constexpr std::array<char, sizeof...(T) + 1> value{sig_char<T>()..., '\0'};
};

#if defined(__FILE_NAME__)
#define CLIO_DETAIL_FILE __FILE_NAME__
#else
#define CLIO_DETAIL_FILE __FILE__
#endif

struct site
{
    std::uint32_t event_id;
    std::uint16_t module;
    std::uint8_t lvl;
    wire::kind k;
};

inline constexpr std::size_t k_desc_fixed = 17;

template <wire::kind K, fixed_string Mod, std::uint8_t Lvl, fixed_string Text, fixed_string File,
          std::uint32_t Line, class Sig, fixed_string Fields>
struct descriptor
{
    using sig = sig_string<Sig>;
    static constexpr bool with_location = CLIO_ENABLE_SOURCE_LOCATION != 0;
    static constexpr std::size_t file_len = with_location ? File.size() : 0;
    static constexpr std::size_t size = k_desc_fixed + Mod.size() + 1 + Text.size() + 1 + file_len +
                                        1 + sig::count + 1 + Fields.size() + 1;

    static constexpr std::uint32_t compute_id() noexcept
    {
        std::uint32_t h = k_fnv_offset;
        h = fnv1a_byte(static_cast<std::uint8_t>(K), h);
        h = fnv1a_byte(Lvl, h);
        h = fnv1a(Mod.data, Mod.size(), h);
        h = fnv1a_byte(0, h);
        h = fnv1a(Text.data, Text.size(), h);
        h = fnv1a_byte(0, h);
        h = fnv1a(sig::value.data(), sig::count, h);
        return h;
    }

    static constexpr site meta{compute_id(), ::clio::module_id(Mod.data), Lvl, K};

    static constexpr std::array<std::uint8_t, size> make() noexcept
    {
        static_assert(size <= 0xFFFFU, "Clio descriptor exceeds maximum 16-bit size");
        static_assert(sig::count <= 0xFFU, "Clio descriptor exceeds maximum 8-bit argument count");
        static_assert(Lvl <= CLIO_LEVEL_EMERGENCY, "Clio descriptor level out of range");
        std::array<std::uint8_t, size> b{};
        std::size_t p = 0;
        auto put8 = [&](std::uint32_t v) { b[p++] = static_cast<std::uint8_t>(v); };
        auto put16 = [&](std::uint32_t v)
        {
            put8(v & 0xFFU);
            put8((v >> 8U) & 0xFFU);
        };
        auto put32 = [&](std::uint32_t v)
        {
            put16(v & 0xFFFFU);
            put16(v >> 16U);
        };
        auto puts = [&](const char* s, std::size_t n)
        {
            for (std::size_t i = 0; i < n; ++i)
            {
                put8(static_cast<std::uint8_t>(s[i]));
            }
            put8(0);
        };
        put8('C');
        put8('L');
        put8('D');
        put8('1');
        put16(static_cast<std::uint32_t>(size));
        put8(static_cast<std::uint8_t>(K));
        put8(Lvl);
        put32(meta.event_id);
        put16(meta.module);
        put16(with_location ? (Line > 0xFFFFU ? 0xFFFFU : Line) : 0U);
        put8(static_cast<std::uint32_t>(sig::count));
        puts(Mod.data, Mod.size());
        puts(Text.data, Text.size());
        puts(File.data, file_len);
        puts(sig::value.data(), sig::count);
        puts(Fields.data, Fields.size());
        return b;
    }
};

} // namespace clio::detail

// Emits the dictionary entry for descriptor type D into the dictionary section.
#define CLIO_DETAIL_DICT_ENTRY(D)                                                                  \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] static constexpr auto clio_dict_entry_ =        \
        D::make()
