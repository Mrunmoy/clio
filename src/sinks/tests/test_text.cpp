// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/log.hpp"
#include "clio/sinks/dispatcher.hpp"
#include "clio/sinks/text_sink.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace clio;
using namespace clio::sinks;

namespace
{
std::string fmt(std::string_view f, std::initializer_list<std::vector<std::uint8_t>> args,
                std::size_t cap = 256, status* st = nullptr)
{
    std::vector<std::uint8_t> area;
    for (auto& a : args)
    {
        area.insert(area.end(), a.begin(), a.end());
    }
    std::vector<char> buf(cap);
    text_buffer out(buf.data(), cap);
    const status s =
        format_args(f, {area.data(), area.size()}, static_cast<std::uint8_t>(args.size()), out);
    if (st != nullptr)
    {
        *st = s;
    }
    return std::string(out.view());
}

std::vector<std::uint8_t> u(std::uint64_t v)
{
    std::uint8_t b[16];
    wire::writer w(b, sizeof b);
    w.u8(0x02);
    w.uleb(v);
    return {b, b + w.size()};
}
std::vector<std::uint8_t> i(std::int64_t v)
{
    std::uint8_t b[16];
    wire::writer w(b, sizeof b);
    w.u8(0x03);
    w.sleb_zigzag(v);
    return {b, b + w.size()};
}
std::vector<std::uint8_t> s(std::string_view v)
{
    std::vector<std::uint8_t> b{0x06, static_cast<std::uint8_t>(v.size())};
    b.insert(b.end(), v.begin(), v.end());
    return b;
}
std::vector<std::uint8_t> d(double v)
{
    std::uint8_t b[16];
    wire::writer w(b, sizeof b);
    std::uint64_t bits;
    std::memcpy(&bits, &v, 8);
    w.u8(0x05);
    w.u64(bits);
    return {b, b + w.size()};
}

std::string f64(double v)
{
    char b[64];
    text_buffer t(b, sizeof b);
    t.put_f64(v);
    return std::string(t.view());
}
} // namespace

TEST(TextFormat, Placeholders)
{
    EXPECT_EQ(fmt("a {} b {} c", {u(1), i(-2)}), "a 1 b -2 c");
    EXPECT_EQ(fmt("{{}} {}", {s("x")}), "{} x");
    EXPECT_EQ(fmt("hex {:x}", {u(255)}), "hex 0xff");
    EXPECT_EQ(fmt("{} {}", {u(1)}), "1 {?}");
    EXPECT_EQ(fmt("only", {u(1), s("y")}), "only [1, y]");
    EXPECT_EQ(fmt("unterminated {", {u(5)}), "unterminated { [5]");
    EXPECT_EQ(fmt("ctl {}", {s("a\nb\x01")}), "ctl a\\nb\\x01");
    EXPECT_EQ(fmt("{}", {std::vector<std::uint8_t>{0x01, 1}}), "true");
    EXPECT_EQ(fmt("{}", {std::vector<std::uint8_t>{0x07, 2, 0xAB, 0x01}}), "ab01");
    EXPECT_EQ(fmt("{}", {std::vector<std::uint8_t>{0x0A, 'q'}}), "q");
    EXPECT_EQ(fmt("{}", {std::vector<std::uint8_t>{0x09, 0x10}}), "0x10");
    EXPECT_EQ(fmt("{}", {i(INT64_MIN)}), "-9223372036854775808");
    EXPECT_EQ(fmt("{}", {u(UINT64_MAX)}), "18446744073709551615");
}

TEST(TextFormat, MalformedArgumentsReportCorrupt)
{
    status st = status::ok;
    std::string r = fmt("v={}", {std::vector<std::uint8_t>{0x02, 0x80}}, 64, &st);
    EXPECT_EQ(st, status::corrupt);
    EXPECT_EQ(r, "v={?}");
    fmt("v={}", {std::vector<std::uint8_t>{0x06, 50, 'a'}}, 64, &st);
    EXPECT_EQ(st, status::corrupt);
}

TEST(TextFormat, BoundedOutput)
{
    status st = status::ok;
    std::string r = fmt("0123456789{}", {s("abcdef")}, 12, &st);
    EXPECT_EQ(r, "0123456789ab");
}

TEST(TextFormat, Floats)
{
    EXPECT_EQ(f64(0.0), "0");
    EXPECT_EQ(f64(1.5), "1.5");
    EXPECT_EQ(f64(-2.25), "-2.25");
    EXPECT_EQ(f64(0.1), "0.1");
    EXPECT_EQ(f64(3.9999999), "4");
    EXPECT_EQ(f64(123456.000001), "123456.000001");
    EXPECT_EQ(f64(1e20), "1e20");
    EXPECT_EQ(f64(2.5e-7), "2.5e-7");
    EXPECT_EQ(f64(9.9999999e20), "1e21");
    double nan = 0.0 / 0.0;
    EXPECT_EQ(f64(nan), "nan");
    EXPECT_EQ(f64(1e308 * 10), "inf");
    EXPECT_EQ(fmt("{}", {d(-0.5)}), "-0.5");
}

namespace
{
struct line_capture
{
    std::vector<std::string> lines;
    status reply = status::ok;
    static status write(void* c, const char* t, std::size_t n) noexcept
    {
        auto* self = static_cast<line_capture*>(c);
        self->lines.emplace_back(t, n);
        return self->reply;
    }
};

struct TextSinkTest : ::testing::Test
{
    alignas(8) std::uint8_t mem[4096]{};
    buffer::mpsc_ring ring;
    log::logger lg;
    dispatcher disp;
    line_capture cap;
    char line[160];
    text_sink ts;

    void SetUp() override
    {
        ASSERT_EQ(ring.init(mem, sizeof mem), status::ok);
        ASSERT_EQ(lg.init(ring), status::ok);
        dispatcher_config cfg;
        cfg.emit_loss_records = false;
        ASSERT_EQ(disp.init(ring, cfg), status::ok);
        format_options o;
        o.timestamp = false;
        ASSERT_EQ(ts.init({&line_capture::write, &cap}, line, sizeof line, nullptr, o), status::ok);
        ASSERT_EQ(disp.attach(ts), status::ok);
        log::install(&lg);
    }
    void TearDown() override
    {
        log::install(nullptr);
    }
};
} // namespace

TEST_F(TextSinkTest, FormatsMacroCallSitesThroughLinkedDictionary)
{
    ASSERT_FALSE(dictionary::linked().empty());
    CLIO_LOG_M(storage, WARNING, "wrote {} bytes to {} ({:x})", 512U, "flash", 0xBEEFU);
    unsigned blocks = 7;
    int delta = -3;
    CLIO_EVENT_M(storage, block_erased, blocks, delta);
    CLIO_LOG_M(storage, INFO, "no args");
    disp.drain(10);
    ASSERT_EQ(cap.lines.size(), 3U);
    EXPECT_EQ(cap.lines[0], "WARNING storage: wrote 512 bytes to flash (0xbeef)\n");
    EXPECT_EQ(cap.lines[1], "INFO storage: block_erased blocks=7 delta=-3\n");
    EXPECT_EQ(cap.lines[2], "INFO storage: no args\n");
}

TEST_F(TextSinkTest, TextRecordsAndUnknownIds)
{
    ASSERT_EQ(lg.emit_text(module_id("stdio"), level::error, 0, "boom\n"), status::ok);
    detail::site unknown{0xDEADBEEF, 0x4242, 2, wire::kind::log};
    ASSERT_EQ(lg.emit(unknown, 1U, "z"), status::ok);
    disp.drain(10);
    ASSERT_EQ(cap.lines.size(), 2U);
    EXPECT_EQ(
        cap.lines[0], "ERROR module#0x" +
                          []
                          {
                              char b[8];
                              std::snprintf(b, sizeof b, "%04x", module_id("stdio"));
                              return std::string(b);
                          }() +
                          ": boom\n");
    EXPECT_EQ(cap.lines[1], "INFO module#0x4242: log 0xdeadbeef [1, z]\n");
}

TEST_F(TextSinkTest, TruncatesButKeepsNewline)
{
    char small[24];
    text_sink t2;
    format_options o;
    o.timestamp = false;
    ASSERT_EQ(t2.init({&line_capture::write, &cap}, small, sizeof small, nullptr, o), status::ok);
    ASSERT_EQ(disp.detach(ts), status::ok);
    ASSERT_EQ(disp.attach(t2), status::ok);
    ASSERT_EQ(lg.emit_text(0, level::info, 0, "a long line that will not fit"), status::ok);
    disp.drain(10);
    ASSERT_EQ(cap.lines.size(), 1U);
    EXPECT_EQ(cap.lines[0].size(), sizeof small);
    EXPECT_EQ(cap.lines[0].back(), '\n');
    EXPECT_EQ(t2.stats().accepted, 1U);
}

TEST_F(TextSinkTest, WriterBackpressureIsDrop)
{
    cap.reply = status::would_block;
    ASSERT_EQ(lg.emit_text(0, level::info, 0, "x"), status::ok);
    disp.drain(10);
    EXPECT_EQ(ts.stats().dropped, 1U);
}

TEST_F(TextSinkTest, LossRecordAndTimestamp)
{
    std::uint64_t now = 42;
    clock_source clk{[](void* c) noexcept { return *static_cast<std::uint64_t*>(c); }, &now,
                     clock_domain{3, clock_kind::monotonic, sync_state::unknown, 64, 0, 0}};
    dispatcher d2;
    dispatcher_config cfg;
    cfg.clock = &clk;
    ASSERT_EQ(d2.init(ring, cfg), status::ok);
    format_options o;
    char b[128];
    text_sink t3;
    ASSERT_EQ(t3.init({&line_capture::write, &cap}, b, sizeof b, nullptr, o), status::ok);
    ASSERT_EQ(d2.attach(t3), status::ok);
    std::uint8_t big[4000] = {};
    EXPECT_EQ(ring.write(big, sizeof big), status::no_space); // too large: counter 2
    ASSERT_EQ(d2.drain(10), 0U);
    ASSERT_EQ(cap.lines.size(), 1U);
    EXPECT_EQ(cap.lines[0], "[42@d3] loss ring_too_large=1\n");
}

TEST(Dictionary, ParsesDescriptorBytesAndRejectsGarbage)
{
    using D = detail::descriptor<wire::kind::log, "net", 4, "link {} down", "f.cpp", 12,
                                 detail::type_list<unsigned>, "">;
    constexpr auto bytes = D::make();
    std::vector<std::uint8_t> section = {0xAA, 'C', 'L', 'D'}; // junk and a false magic start
    section.insert(section.end(), bytes.begin(), bytes.end());
    section.push_back(0);
    section.insert(section.end(), bytes.begin(), bytes.end() - 3); // truncated copy
    dictionary dict({section.data(), section.size()});
    dict_entry e{};
    ASSERT_EQ(dict.find(D::meta.event_id, e), status::ok);
    EXPECT_EQ(e.module_name, "net");
    EXPECT_EQ(e.text, "link {} down");
    EXPECT_EQ(e.signature, "u");
    EXPECT_EQ(e.module, module_id("net"));
    EXPECT_EQ(e.line, CLIO_ENABLE_SOURCE_LOCATION ? 12 : 0);
    int count = 0;
    dict.for_each(
        [&](const dict_entry&)
        {
            ++count;
            return true;
        });
    EXPECT_EQ(count, 1);
    std::string_view name;
    EXPECT_EQ(dict.module_name(module_id("net"), name), status::ok);
    EXPECT_EQ(dict.find(1, e), status::not_found);

    // Every truncation of a valid entry is rejected without reading out of bounds.
    for (std::size_t n = 0; n < bytes.size(); ++n)
    {
        std::size_t used = 0;
        EXPECT_NE(parse_dict_entry({bytes.data(), n}, e, used), status::ok) << n;
    }
}

TEST(TextFormat, ZeroCapacityReserveAndReleaseDoesNotWriteOutOfBounds)
{
    char guard[4] = {'A', 'B', 'C', 'D'};
    text_buffer tb(guard + 1, 0);
    tb.reserve_tail(1);
    tb.put("hello");
    tb.release_tail(1);
    tb.put('\n');
    EXPECT_EQ(tb.size(), 0U);
    EXPECT_TRUE(tb.truncated());
    EXPECT_EQ(guard[0], 'A');
    EXPECT_EQ(guard[1], 'B');
    EXPECT_EQ(guard[2], 'C');
    EXPECT_EQ(guard[3], 'D');

    text_buffer null_tb(nullptr, 16);
    null_tb.reserve_tail(1);
    null_tb.put("x");
    null_tb.release_tail(1);
    null_tb.put('\n');
    EXPECT_EQ(null_tb.size(), 0U);
    EXPECT_TRUE(null_tb.truncated());
}
