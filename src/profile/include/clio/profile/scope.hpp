// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Profiler lookup for CLIO_PROFILE_SCOPE and the RAII scope it declares.
//
// set_resolver / install / set_enabled are configuration calls (make them before
// instrumentation runs). current(), enabled() and the scoped class are safe in any context whose
// resolver result is that context's own profiler.

#pragma once

#include "clio/core/descriptor.hpp"
#include "clio/core/fixed_string.hpp"
#include "clio/core/wire.hpp"
#include "clio/profile/profiler.hpp"

#include <atomic>
#include <cstdint>

namespace clio::profile
{

using resolver_fn = profiler* (*)(void* ctx) noexcept;

// Resolver returning the calling context's profiler (nullptr: do not measure).
void set_resolver(resolver_fn fn, void* ctx) noexcept;
// Single-context convenience: every scope uses `p` (replaces any resolver).
void install(profiler* p) noexcept;
void set_enabled(bool on) noexcept;

namespace detail
{
extern std::atomic<bool> g_enabled;

[[nodiscard]] inline bool active() noexcept
{
    return g_enabled.load(std::memory_order_relaxed);
}

template <fixed_string Mod, fixed_string Name, fixed_string File, std::uint32_t Line>
using scope_desc = ::clio::detail::descriptor<
    wire::kind::profile, Mod, k_profile_level, Name, File, Line,
    ::clio::detail::type_list<std::uint32_t, std::uint64_t, std::uint64_t, std::uint64_t,
                              std::uint64_t>,
    "scope_id,calls,inclusive_ticks,exclusive_ticks,max_inclusive_ticks">;
} // namespace detail

[[nodiscard]] profiler* current() noexcept;

class scoped
{
public:
    scoped(const ::clio::detail::site& s, const char* name) noexcept
    {
        if (detail::active())
        {
            m_profiler = current();
            if (m_profiler != nullptr &&
                m_profiler->enter(s.event_id, name, s.module) == status::unsupported)
            {
                m_profiler = nullptr;
            }
        }
    }
    ~scoped()
    {
        if (m_profiler != nullptr)
        {
            (void)m_profiler->exit();
        }
    }
    scoped(const scoped&) = delete;
    scoped& operator=(const scoped&) = delete;

private:
    profiler* m_profiler = nullptr;
};

} // namespace clio::profile
