// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Dictionary identities of the text records produced by the compatibility bridges.
//
// Each bridge emits kind-3 (text) records with one string argument under a fixed module name
// ("stdio", "iostream", "syslog"). Their event ids follow docs/EVENT_FORMAT.md "Identities" with
// text "{}" and signature "s", and the bridge sources place matching entries in the dictionary
// section, so host tools and the device text sink resolve the module name.

#pragma once

#include "clio/core/descriptor.hpp"
#include "clio/core/types.hpp"

#include <cstdint>
#include <string_view>

namespace clio::compat
{

template <fixed_string Mod, std::uint8_t Lvl>
using text_descriptor = ::clio::detail::descriptor<wire::kind::text, Mod, Lvl, "{}", "", 0,
                                                   ::clio::detail::type_list<std::string_view>, "">;

// Event id of a bridge text record for (module, level) without needing a descriptor instance.
template <fixed_string Mod>
[[nodiscard]] constexpr std::uint32_t text_event_id(level l) noexcept
{
    switch (l)
    {
        case level::trace: return text_descriptor<Mod, 0>::meta.event_id;
        case level::debug: return text_descriptor<Mod, 1>::meta.event_id;
        case level::info: return text_descriptor<Mod, 2>::meta.event_id;
        case level::notice: return text_descriptor<Mod, 3>::meta.event_id;
        case level::warning: return text_descriptor<Mod, 4>::meta.event_id;
        case level::error: return text_descriptor<Mod, 5>::meta.event_id;
        case level::critical: return text_descriptor<Mod, 6>::meta.event_id;
        case level::alert: return text_descriptor<Mod, 7>::meta.event_id;
        case level::emergency: return text_descriptor<Mod, 8>::meta.event_id;
        default: return 0;
    }
}

} // namespace clio::compat

// Places the dictionary entries for all nine levels of a bridge module (namespace scope, once
// per module per image).
#define CLIO_COMPAT_TEXT_DICTIONARY(MOD)                                                           \
    namespace                                                                                      \
    {                                                                                              \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_compat_dict_0 =             \
        ::clio::compat::text_descriptor<MOD, 0>::make();                                           \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_compat_dict_1 =             \
        ::clio::compat::text_descriptor<MOD, 1>::make();                                           \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_compat_dict_2 =             \
        ::clio::compat::text_descriptor<MOD, 2>::make();                                           \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_compat_dict_3 =             \
        ::clio::compat::text_descriptor<MOD, 3>::make();                                           \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_compat_dict_4 =             \
        ::clio::compat::text_descriptor<MOD, 4>::make();                                           \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_compat_dict_5 =             \
        ::clio::compat::text_descriptor<MOD, 5>::make();                                           \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_compat_dict_6 =             \
        ::clio::compat::text_descriptor<MOD, 6>::make();                                           \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_compat_dict_7 =             \
        ::clio::compat::text_descriptor<MOD, 7>::make();                                           \
    [[gnu::used, gnu::section(CLIO_DICT_SECTION)]] constexpr auto clio_compat_dict_8 =             \
        ::clio::compat::text_descriptor<MOD, 8>::make();                                           \
    }                                                                                              \
    static_assert(true)
