// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#pragma once

#include <cstddef>

namespace clio
{

// String literal usable as a non-type template parameter.
template <std::size_t N>
struct fixed_string
{
    char data[N]{};

    constexpr fixed_string(const char (&s)[N]) noexcept // NOLINT(google-explicit-constructor)
    {
        for (std::size_t i = 0; i < N; ++i)
        {
            data[i] = s[i];
        }
    }

    [[nodiscard]] static constexpr std::size_t size() noexcept
    {
        return N - 1;
    }
};

} // namespace clio
