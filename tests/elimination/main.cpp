// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include <cstdio>

#if ELIM_RUNTIME_FILTER
#include "clio/log/logger.hpp"
#endif

extern "C" unsigned elim_work(unsigned n);
extern "C" int g_side_effects;

int main()
{
#if ELIM_RUNTIME_FILTER
    static clio::log::filter f;
    f.set_global(clio::level::error);
    clio::log::install_filter(&f);
#endif
    const unsigned r = elim_work(5);
    std::printf("result=%u side_effects=%d\n", r, g_side_effects);
    return r == 35U ? 0 : 1;
}
