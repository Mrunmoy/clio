// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Deterministic test-only random sources. Not suitable for real trace ids.

#pragma once

#include "clio/distributed/trace_context.hpp"

#include <random>

namespace clio_test
{

struct seeded_rng
{
    std::mt19937_64 engine;
    explicit seeded_rng(std::uint64_t seed)
        : engine(seed)
    {
    }
    static clio::status fill(void* ctx, std::uint8_t* dst, std::size_t n) noexcept
    {
        auto* self = static_cast<seeded_rng*>(ctx);
        for (std::size_t i = 0; i < n; ++i)
        {
            dst[i] = static_cast<std::uint8_t>(self->engine());
        }
        return clio::status::ok;
    }
    clio::distributed::random_source source()
    {
        return {&fill, this};
    }
};

} // namespace clio_test
