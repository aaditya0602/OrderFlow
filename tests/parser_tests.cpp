#include <gtest/gtest.h>

#include <sstream>

#include "orderflow/itch_parser.hpp"

namespace orderflow {
namespace {

using Bytes = std::vector<std::byte>;

constexpr InstrumentId kLocate = 0x1234;
constexpr Timestamp kMaxTime = 0xFFFF'FFFF'FFFF;  // 48 bits
constexpr OrderId kId = 0x0102'0304'0506'0708;
constexpr OrderId kNewId = 0xF1F2'F3F4'F5F6'F7F8;
constexpr std::uint32_t kShares = 0x8000'0001;
constexpr std::uint32_t kPrice = 0xFFFF'FFFE;

struct Builder {
    Bytes bytes;

    explicit Builder(char type, InstrumentId locate = kLocate, Timestamp time = kMaxTime) {
        ch(type).be(locate, 2).be(0xABCD, 2).be(time, 6);
    }
    Builder& be(std::uint64_t value, int width) {
        for (int i = width - 1; i >= 0; --i) bytes.push_back(std::byte(value >> (8 * i)));
        return *this;
    }
    Builder& ch(char c) { return be(static_cast<unsigned char>(c), 1); }
    Builder& text(std::string_view s, std::size_t width) {
        for (std::size_t i = 0; i < width; ++i) ch(i < s.size() ? s[i] : ' ');
        return *this;
    }
    Builder& pad(std::size_t size) {
        bytes.resize(size);
        return *this;
    }
};

Bytes add(char type, char side) {
    Builder b(type);
    b.be(kId, 8).ch(side).be(kShares, 4).text("ACME", 8).be(kPrice, 4);
    if (type == 'F') b.text("NSDQ", 4);
    return b.bytes;
}

Bytes executeWithPrice(char printable) {
    return Builder('C').be(kId, 8).be(kShares, 4).be(99, 8).ch(printable).be(kPrice, 4).bytes;
}

Bytes directory(InstrumentId locate, std::string_view symbol) {
    return Builder('R', locate).text(symbol, 8).pad(39).bytes;
}

Event expected(EventType type) {
    Event e;
    e.type = type;
    e.instrument = kLocate;
    e.timestamp = kMaxTime;
    e.id = kId;
    return e;
}

// Starts from a dirty Event so that unused fields must be cleared by the parser.
void expectEvent(const Bytes& message, const Event& want) {
    ItchParser parser;
    Event got{1, 2, 3, 4, 5, 6, EventType::Replace, Side::Sell};
    ASSERT_EQ(parser.parse(message, got), ParseStatus::Event);
    EXPECT_EQ(got, want);
    EXPECT_EQ(parser.stats().events, 1u);
    EXPECT_EQ(parser.stats().by_type[std::to_integer<std::uint8_t>(message[0])], 1u);
}

TEST(Parser, AddMessages) {
    for (char type : {'A', 'F'}) {
        for (char side : {'B', 'S'}) {
            Event e = expected(EventType::Add);
            e.side = side == 'B' ? Side::Buy : Side::Sell;
            e.quantity = kShares;
            e.price = kPrice;
            expectEvent(add(type, side), e);
        }
    }
}

TEST(Parser, ExecuteCancelDeleteReplace) {
    Event e = expected(EventType::Execute);
    e.quantity = kShares;
    expectEvent(Builder('E').be(kId, 8).be(kShares, 4).be(99, 8).bytes, e);
    e.price = kPrice;
    expectEvent(executeWithPrice('Y'), e);

    e = expected(EventType::Cancel);
    e.quantity = kShares;
    expectEvent(Builder('X').be(kId, 8).be(kShares, 4).bytes, e);

    expectEvent(Builder('D').be(kId, 8).bytes, expected(EventType::Delete));

    e = expected(EventType::Replace);
    e.new_id = kNewId;
    e.quantity = kShares;
    e.price = kPrice;
    expectEvent(Builder('U').be(kId, 8).be(kNewId, 8).be(kShares, 4).be(kPrice, 4).bytes, e);
}

// Written by hand, independent of Builder.
TEST(Parser, LiteralAddOrder) {
    constexpr unsigned char raw[] = {
        0x41,                                            // 'A'
        0x00, 0x07,                                      // locate 7
        0x00, 0x02,                                      // tracking
        0x1F, 0x1A, 0xCE, 0xD9, 0xF0, 0x00,              // 34'200 s
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2A,  // order 42
        0x53,                                            // 'S'
        0x00, 0x00, 0x01, 0x2C,                          // 300 shares
        0x41, 0x41, 0x50, 0x4C, 0x20, 0x20, 0x20, 0x20,  // "AAPL"
        0x00, 0x16, 0xE3, 0x60,                          // 150.0000
    };
    ItchParser parser;
    Event got;
    ASSERT_EQ(parser.parse(std::as_bytes(std::span(raw)), got), ParseStatus::Event);
    const Event want{34'200'000'000'000, 42, 0, 1'500'000, 300, 7, EventType::Add, Side::Sell};
    EXPECT_EQ(got, want);
}

TEST(Parser, NonBookMessagesAreLengthChecked) {
    const std::pair<char, std::size_t> kinds[] = {
        {'S', 12}, {'R', 39}, {'H', 25}, {'Y', 20}, {'L', 26}, {'V', 35}, {'W', 12}, {'K', 28},
        {'J', 35}, {'h', 21}, {'P', 44}, {'Q', 40}, {'B', 19}, {'I', 50}, {'N', 20}, {'O', 48}};
    ItchParser parser;
    const Event untouched{1, 2, 3, 4, 5, 6, EventType::Replace, Side::Sell};
    Event out = untouched;
    for (auto [type, size] : kinds) {
        SCOPED_TRACE(type);
        EXPECT_EQ(parser.parse(Builder(type).pad(size).bytes, out), ParseStatus::NonBook);
        EXPECT_EQ(parser.parse(Builder(type).pad(size - 1).bytes, out), ParseStatus::Malformed);
        EXPECT_EQ(parser.parse(Builder(type).pad(size + 1).bytes, out), ParseStatus::Malformed);
        EXPECT_EQ(parser.stats().by_type[static_cast<unsigned char>(type)], 3u);
    }
    EXPECT_EQ(out, untouched);
    EXPECT_EQ(parser.stats().non_book, std::size(kinds));
    EXPECT_EQ(parser.stats().malformed, 2 * std::size(kinds));
    EXPECT_EQ(parser.stats().events, 0u);
}

TEST(Parser, BadInputAndStats) {
    ItchParser parser;
    const Event untouched{1, 2, 3, 4, 5, 6, EventType::Replace, Side::Sell};
    Event out = untouched;
    for (char type : {'A', 'F', 'E', 'C', 'X', 'D', 'U'}) {
        EXPECT_EQ(parser.parse(Builder(type).bytes, out), ParseStatus::Malformed) << type;
        EXPECT_EQ(parser.parse(Builder(type).pad(64).bytes, out), ParseStatus::Malformed) << type;
    }
    EXPECT_EQ(parser.parse(add('A', 'x'), out), ParseStatus::Malformed);
    EXPECT_EQ(parser.parse(add('F', ' '), out), ParseStatus::Malformed);
    EXPECT_EQ(parser.parse(Builder('z').pad(36).bytes, out), ParseStatus::Unsupported);
    EXPECT_EQ(parser.parse({}, out), ParseStatus::Malformed);
    EXPECT_EQ(out, untouched);
    EXPECT_EQ(parser.stats().malformed, 17u);
    EXPECT_EQ(parser.stats().unsupported, 1u);
    EXPECT_EQ(parser.stats().by_type['z'], 1u);
    EXPECT_EQ(parser.stats().by_type['A'], 3u);

    EXPECT_EQ(parser.parse(executeWithPrice('N'), out), ParseStatus::Event);
    EXPECT_EQ(parser.parse(executeWithPrice('Y'), out), ParseStatus::Event);
    EXPECT_EQ(parser.stats().non_printable_executions, 1u);
    EXPECT_EQ(parser.stats().events, 2u);
}

TEST(Parser, SymbolDirectory) {
    ItchParser parser;
    Event out;
    EXPECT_EQ(parser.symbol(5), "");
    EXPECT_EQ(parser.locate("ACME"), std::nullopt);
    EXPECT_EQ(parser.parse(directory(5, "ACME"), out), ParseStatus::NonBook);
    const std::string_view held = parser.symbol(5);
    EXPECT_EQ(parser.parse(directory(65535, "LONGNAME"), out), ParseStatus::NonBook);
    EXPECT_EQ(held, "ACME");
    EXPECT_EQ(parser.symbol(65535), "LONGNAME");
    EXPECT_EQ(parser.symbol(4), "");
    EXPECT_EQ(parser.locate("ACME"), InstrumentId{5});
    EXPECT_EQ(parser.locate("LONGNAME"), InstrumentId{65535});
    EXPECT_EQ(parser.locate(""), std::nullopt);
    parser.setSymbol(9, "MANUAL");
    EXPECT_EQ(parser.locate("MANUAL"), InstrumentId{9});
}

std::string frame(const Bytes& message) {
    std::string s{static_cast<char>(message.size() >> 8), static_cast<char>(message.size())};
    for (std::byte b : message) s.push_back(static_cast<char>(b));
    return s;
}

Bytes payload(std::size_t size, int seed) {
    Bytes b(size);
    for (std::size_t i = 0; i < size; ++i) b[i] = std::byte(i + static_cast<std::size_t>(seed));
    return b;
}

std::vector<Bytes> payloads() {
    return {payload(36, 1), payload(1, 2), payload(300, 3), payload(19, 4)};
}

std::string stream() {
    std::string s;
    for (const Bytes& m : payloads()) s += frame(m);
    return s;
}

class FrameReader : public ::testing::TestWithParam<std::size_t> {};

bool nextEquals(ItchFrameReader& reader, const Bytes& want) {
    std::span<const std::byte> got;
    return reader.next(got) && Bytes(got.begin(), got.end()) == want;
}

TEST_P(FrameReader, ReadsAllFramesAndSeeks) {
    std::istringstream in(stream());
    ItchFrameReader reader(in, GetParam());
    const auto want = payloads();
    std::vector<std::uint64_t> offsets;
    for (const Bytes& m : want) {
        offsets.push_back(reader.offset());
        ASSERT_TRUE(nextEquals(reader, m));
    }
    std::span<const std::byte> got;
    EXPECT_FALSE(reader.next(got));
    EXPECT_FALSE(reader.next(got));
    EXPECT_FALSE(reader.truncated());
    EXPECT_EQ(reader.offset(), stream().size());

    for (std::size_t i : {2u, 0u, 3u, 1u}) {
        reader.seek(offsets[i]);
        EXPECT_EQ(reader.offset(), offsets[i]);
        ASSERT_TRUE(nextEquals(reader, want[i]));
    }
}

TEST_P(FrameReader, PeekWalksAheadWithoutConsuming) {
    // The zero length ends the session, so the frame after it must not be seen.
    std::istringstream in(stream() + std::string(2, '\0') + stream());
    ItchFrameReader reader(in, GetParam());
    const auto want = payloads();
    std::span<const std::byte> got;
    EXPECT_FALSE(reader.peek(got));  // nothing is buffered yet

    for (int pass = 0; pass < 2; ++pass) {
        std::size_t peeked = 0;
        for (std::size_t i = 0; i < want.size(); ++i) {
            const std::uint64_t offset = reader.offset();
            ASSERT_TRUE(nextEquals(reader, want[i]));
            EXPECT_EQ(reader.offset(), offset + 2 + want[i].size());
            peeked = std::max(peeked, i + 1);
            for (const std::uint64_t after = reader.offset(); reader.peek(got); ++peeked) {
                ASSERT_LT(peeked, want.size());
                EXPECT_EQ(Bytes(got.begin(), got.end()), want[peeked]);
                EXPECT_EQ(reader.offset(), after);
            }
        }
        if (GetParam() >= stream().size()) {
            EXPECT_EQ(peeked, want.size());
        }
        EXPECT_FALSE(reader.next(got));
        reader.seek(0);
    }
}

TEST_P(FrameReader, Truncation) {
    const std::string first = frame(payload(20, 7));
    // Cut inside the second length prefix, right after it, and inside the body.
    for (std::size_t extra : {1u, 2u, 3u, 21u}) {
        std::istringstream in(first + first.substr(0, extra));
        ItchFrameReader reader(in, GetParam());
        std::span<const std::byte> got;
        ASSERT_TRUE(reader.next(got));
        EXPECT_FALSE(reader.next(got)) << extra;
        EXPECT_TRUE(reader.truncated()) << extra;
        EXPECT_FALSE(reader.next(got));
        EXPECT_TRUE(reader.truncated());
        EXPECT_EQ(reader.offset(), first.size());
        reader.seek(0);
        EXPECT_FALSE(reader.truncated());
        EXPECT_TRUE(reader.next(got));
    }
}

TEST_P(FrameReader, ZeroLengthEndsSession) {
    const std::string first = frame(payload(20, 7));
    std::istringstream in(first + std::string(2, '\0') + first);
    ItchFrameReader reader(in, GetParam());
    std::span<const std::byte> got;
    ASSERT_TRUE(reader.next(got));
    EXPECT_FALSE(reader.next(got));
    EXPECT_FALSE(reader.next(got));
    EXPECT_FALSE(reader.truncated());
    EXPECT_EQ(reader.offset(), first.size());
}

TEST_P(FrameReader, EmptyInput) {
    std::istringstream in;
    ItchFrameReader reader(in, GetParam());
    std::span<const std::byte> got;
    EXPECT_FALSE(reader.next(got));
    EXPECT_FALSE(reader.truncated());
}

INSTANTIATE_TEST_SUITE_P(BufferSizes, FrameReader, ::testing::Values(0, 1, 3, 64, 1 << 20));

}  // namespace
}  // namespace orderflow
