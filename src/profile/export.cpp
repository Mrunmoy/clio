// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/profile/export.hpp"

namespace clio::profile
{

status export_scope(log::logger& l, const scope_entry& e) noexcept
{
    const ::clio::detail::site s{e.id, e.module_id, k_profile_level, wire::kind::profile};
    return l.emit(s, e.id, e.calls, e.inclusive, e.exclusive, e.max_inclusive);
}

export_result export_all(log::logger& l, const profiler& p) noexcept
{
    export_result r;
    for (std::size_t i = 0; i < p.capacity(); ++i)
    {
        scope_entry e;
        if (p.read(i, e) != status::ok || e.calls == 0)
        {
            continue;
        }
        if (::clio::ok(export_scope(l, e)))
        {
            ++r.exported;
        }
        else
        {
            ++r.failed;
        }
    }
    return r;
}

} // namespace clio::profile
