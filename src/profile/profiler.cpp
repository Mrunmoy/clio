// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/profile/profiler.hpp"

namespace clio::profile
{

namespace
{
std::uint64_t mask_for(std::uint8_t bits) noexcept
{
    return (bits == 0 || bits >= 64) ? ~std::uint64_t{0} : ((std::uint64_t{1} << bits) - 1U);
}

void bump(std::uint32_t& c) noexcept
{
    if (c != 0xFFFFFFFFU)
    {
        ++c;
    }
}

std::uint64_t sat_add(std::uint64_t a, std::uint64_t b) noexcept
{
    return a > ~std::uint64_t{0} - b ? ~std::uint64_t{0} : a + b;
}
} // namespace

status profiler::init(scope_entry* table, std::size_t table_size, frame* stack, std::size_t depth,
                      const clock_source* clock) noexcept
{
    if (table == nullptr || stack == nullptr || table_size == 0 || table_size >= k_untracked ||
        depth == 0 || depth >= k_untracked)
    {
        return status::invalid_argument;
    }
    m_table = table;
    m_table_size = table_size;
    m_stack = stack;
    m_stack_size = static_cast<std::uint16_t>(depth);
    m_depth = 0;
    m_overflow = 0;
    m_clock = clock;
    m_mask = mask_for(clock != nullptr ? clock->domain.counter_bits : 64);
    m_stats = {};
    for (std::size_t i = 0; i < table_size; ++i)
    {
        table[i] = scope_entry{};
    }
    m_exclusion_depth.store(0, std::memory_order_relaxed);
    m_exclusion_unbalanced.store(0, std::memory_order_relaxed);
    m_excluded_writer = 0;
    m_excluded.store(0);
    return status::ok;
}

void profiler::set_counter_bits(std::uint8_t bits) noexcept
{
    m_mask = mask_for(bits);
}

bool profiler::sample(std::uint64_t& now, std::uint64_t& excluded) const noexcept
{
    // An exclusion that completes between the two reads would be attributed to the wrong side
    // of `now`; retry until no exclusion ended in between (bounded). Never accept a torn read.
    bool have_valid = false;
    std::uint64_t last_ex = 0;
    for (int i = 0; i < 4; ++i)
    {
        std::uint32_t g1 = 0;
        std::uint64_t ex = 0;
        if (!m_excluded.load(ex, &g1))
        {
            continue;
        }
        have_valid = true;
        last_ex = ex;
        const std::uint64_t t = m_clock->now();
        if (m_excluded.generation() == g1)
        {
            now = t;
            excluded = ex;
            return true;
        }
    }
    now = m_clock->now();
    if (have_valid)
    {
        excluded = last_ex;
    }
    return false;
}

std::uint16_t profiler::lookup(std::uint32_t id, const char* name, std::uint16_t module) noexcept
{
    const std::size_t start = id % m_table_size;
    for (std::size_t n = 0; n < m_table_size; ++n)
    {
        const std::size_t i = (start + n) % m_table_size;
        scope_entry& e = m_table[i];
        if (e.id == id)
        {
            return static_cast<std::uint16_t>(i);
        }
        if (e.id == 0)
        {
            e = scope_entry{};
            e.id = id;
            e.name = name;
            e.module_id = module;
            return static_cast<std::uint16_t>(i);
        }
    }
    bump(m_stats.table_full);
    return k_untracked;
}

status profiler::push(std::uint32_t id, std::uint64_t now, std::uint64_t excluded, const char* name,
                      std::uint16_t module) noexcept
{
    if (m_overflow != 0 || m_depth >= m_stack_size)
    {
        ++m_overflow;
        bump(m_stats.stack_overflow);
        return status::no_space;
    }
    const std::uint16_t idx = id != 0 ? lookup(id, name, module) : k_untracked;
    if (idx != k_untracked)
    {
        ++m_table[idx].active;
    }
    m_stack[m_depth] = frame{idx, now, excluded, 0};
    ++m_depth;
    return idx == k_untracked ? status::no_space : status::ok;
}

status profiler::pop(std::uint64_t now, std::uint64_t excluded) noexcept
{
    if (m_overflow != 0)
    {
        // Unmeasured activation: its time stays in the enclosing activation's exclusive time.
        --m_overflow;
        return status::ok;
    }
    if (m_depth == 0)
    {
        bump(m_stats.unmatched_exit);
        return status::not_found;
    }
    --m_depth;
    const frame f = m_stack[m_depth];
    const std::uint64_t wall = elapsed(f.start, now);
    const std::uint64_t stolen =
        excluded > f.excluded_at_start ? excluded - f.excluded_at_start : 0U;
    const std::uint64_t incl = wall > stolen ? wall - stolen : 0U;
    const std::uint64_t excl = incl > f.child ? incl - f.child : 0U;
    if (f.entry != k_untracked)
    {
        scope_entry& e = m_table[f.entry];
        e.calls = sat_add(e.calls, 1);
        --e.active;
        if (e.active == 0)
        {
            e.inclusive = sat_add(e.inclusive, incl);
        }
        e.exclusive = sat_add(e.exclusive, excl);
        if (incl > e.max_inclusive)
        {
            e.max_inclusive = incl;
        }
    }
    if (m_depth != 0)
    {
        // An untracked activation is transparent: its own exclusive time stays with the parent,
        // its measured children count as the parent's children.
        frame& parent = m_stack[m_depth - 1U];
        parent.child = sat_add(parent.child, f.entry != k_untracked ? incl : f.child);
    }
    return status::ok;
}

status profiler::enter(std::uint32_t id, const char* name, std::uint16_t module) noexcept
{
    if (m_clock == nullptr || !m_clock->valid())
    {
        return status::unsupported;
    }
    std::uint64_t now = 0;
    std::uint64_t excluded = 0;
    (void)sample(now, excluded);
    return push(id, now, excluded, name, module);
}

status profiler::exit() noexcept
{
    if (m_clock == nullptr || !m_clock->valid())
    {
        return status::unsupported;
    }
    std::uint64_t now = 0;
    std::uint64_t excluded = 0;
    (void)sample(now, excluded);
    return pop(now, excluded);
}

status profiler::enter_at(std::uint32_t id, std::uint64_t now, const char* name,
                          std::uint16_t module) noexcept
{
    std::uint64_t ex = 0;
    (void)m_excluded.load(ex);
    return push(id, now, ex, name, module);
}

status profiler::exit_at(std::uint64_t now) noexcept
{
    std::uint64_t ex = 0;
    (void)m_excluded.load(ex);
    return pop(now, ex);
}

void profiler::exclude_begin_at(std::uint64_t now) noexcept
{
    const std::uint32_t d = m_exclusion_depth.load(std::memory_order_relaxed);
    if (d == 0)
    {
        m_exclusion_start = now;
    }
    m_exclusion_depth.store(d + 1U, std::memory_order_relaxed);
}

void profiler::exclude_end_at(std::uint64_t now) noexcept
{
    const std::uint32_t d = m_exclusion_depth.load(std::memory_order_relaxed);
    if (d == 0)
    {
        saturating_increment(m_exclusion_unbalanced);
        return;
    }
    m_exclusion_depth.store(d - 1U, std::memory_order_relaxed);
    if (d == 1)
    {
        m_excluded_writer += elapsed(m_exclusion_start, now);
        m_excluded.store(m_excluded_writer);
    }
}

void profiler::exclude_begin() noexcept
{
    if (m_clock != nullptr && m_clock->valid())
    {
        exclude_begin_at(m_clock->now());
    }
}

void profiler::exclude_end() noexcept
{
    if (m_clock != nullptr && m_clock->valid())
    {
        exclude_end_at(m_clock->now());
    }
}

status profiler::read(std::size_t index, scope_entry& out) const noexcept
{
    if (index >= m_table_size || m_table[index].id == 0)
    {
        return status::not_found;
    }
    out = m_table[index];
    return status::ok;
}

status profiler::find(std::uint32_t id, scope_entry& out) const noexcept
{
    if (id == 0 || m_table_size == 0)
    {
        return status::not_found;
    }
    const std::size_t start = id % m_table_size;
    for (std::size_t n = 0; n < m_table_size; ++n)
    {
        const scope_entry& e = m_table[(start + n) % m_table_size];
        if (e.id == id)
        {
            out = e;
            return status::ok;
        }
        if (e.id == 0)
        {
            break;
        }
    }
    return status::not_found;
}

void profiler::reset_totals() noexcept
{
    for (std::size_t i = 0; i < m_table_size; ++i)
    {
        scope_entry& e = m_table[i];
        e.calls = 0;
        e.inclusive = 0;
        e.exclusive = 0;
        e.max_inclusive = 0;
    }
    m_stats = {};
    m_exclusion_unbalanced.store(0, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------------------

status periodic_monitor::init(std::uint64_t period, std::uint64_t deadline,
                              std::uint8_t counter_bits) noexcept
{
    if (period == 0 || deadline == 0)
    {
        return status::invalid_argument;
    }
    m_period = period;
    m_deadline = deadline;
    m_mask = mask_for(counter_bits);
    m_have_release = false;
    m_open = false;
    m_stats = {};
    return status::ok;
}

void periodic_monitor::release(std::uint64_t now) noexcept
{
    if (m_have_release)
    {
        const std::uint64_t interval = (now - m_last_release) & m_mask;
        if (m_stats.jitter_samples == 0 || interval < m_stats.min_interval)
        {
            m_stats.min_interval = interval;
        }
        if (interval > m_stats.max_interval)
        {
            m_stats.max_interval = interval;
        }
        const std::uint64_t jitter =
            interval > m_period ? interval - m_period : m_period - interval;
        if (jitter > m_stats.max_jitter)
        {
            m_stats.max_jitter = jitter;
        }
        m_stats.jitter_sum = sat_add(m_stats.jitter_sum, jitter);
        ++m_stats.jitter_samples;
        if (m_open)
        {
            ++m_stats.overruns;
            if (interval > m_deadline)
            {
                ++m_stats.deadline_misses; // abandoned job: its deadline has passed
            }
        }
    }
    m_last_release = now;
    m_have_release = true;
    m_open = true;
    ++m_stats.activations;
}

void periodic_monitor::complete(std::uint64_t now) noexcept
{
    if (!m_open)
    {
        return;
    }
    m_open = false;
    ++m_stats.completions;
    const std::uint64_t response = (now - m_last_release) & m_mask;
    if (response > m_stats.max_response)
    {
        m_stats.max_response = response;
    }
    if (response > m_deadline)
    {
        ++m_stats.deadline_misses;
    }
}

// ---------------------------------------------------------------------------------------------

struct utilisation::guard
{
    explicit guard(const critical_section* cs) noexcept
        : m_cs(cs)
        , m_state(cs != nullptr ? cs->enter(cs->ctx) : 0U)
    {
    }
    ~guard()
    {
        if (m_cs != nullptr)
        {
            m_cs->exit(m_cs->ctx, m_state);
        }
    }
    guard(const guard&) = delete;
    guard& operator=(const guard&) = delete;

    const critical_section* m_cs;
    std::uint32_t m_state;
};

void utilisation::init(std::uint64_t now, const critical_section* cs,
                       std::uint8_t counter_bits) noexcept
{
    m_cs = cs;
    m_mask = mask_for(counter_bits);
    m_window_start = now;
    m_mark = now;
    m_idle_ticks = 0;
    m_irq_depth = 0;
    m_idle = false;
}

void utilisation::account(std::uint64_t now) noexcept
{
    if (counting())
    {
        m_idle_ticks = sat_add(m_idle_ticks, (now - m_mark) & m_mask);
    }
    m_mark = now;
}

void utilisation::idle_enter(std::uint64_t now) noexcept
{
    const guard g(m_cs);
    account(now);
    m_idle = true;
}

void utilisation::idle_exit(std::uint64_t now) noexcept
{
    const guard g(m_cs);
    account(now);
    m_idle = false;
}

void utilisation::interrupt_enter(std::uint64_t now) noexcept
{
    const guard g(m_cs);
    account(now);
    ++m_irq_depth;
}

void utilisation::interrupt_exit(std::uint64_t now) noexcept
{
    const guard g(m_cs);
    account(now);
    if (m_irq_depth != 0)
    {
        --m_irq_depth;
    }
}

status utilisation::sample(std::uint64_t now, std::uint32_t& busy_ppm) noexcept
{
    const guard g(m_cs);
    account(now);
    const std::uint64_t window = (now - m_window_start) & m_mask;
    if (window == 0)
    {
        return status::invalid_argument;
    }
    const std::uint64_t idle = m_idle_ticks < window ? m_idle_ticks : window;
    const std::uint64_t busy = window - idle;
    // busy * 1e6 / window without overflow: scale both down while busy * 1e6 would overflow.
    std::uint64_t b = busy;
    std::uint64_t w = window;
    while (b > ~std::uint64_t{0} / 1000000U)
    {
        b >>= 1U;
        w >>= 1U;
    }
    busy_ppm = static_cast<std::uint32_t>((b * 1000000U) / (w == 0 ? 1U : w));
    m_window_start = now;
    m_idle_ticks = 0;
    return status::ok;
}

} // namespace clio::profile
