#include <gtest/gtest.h>

#include <chrono>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "orderflow/fast_order_book.hpp"
#include "orderflow/order_book.hpp"
#include "orderflow/replay_engine.hpp"

namespace orderflow {
namespace {

// Builds a length-prefixed ITCH 5.0 stream.
class Feed {
public:
    Feed& directory(InstrumentId locate, std::string_view symbol) {
        begin('R', locate, 0);
        padded(symbol);
        body_.resize(39, ' ');
        return end();
    }
    Feed& add(InstrumentId locate, Timestamp ts, OrderId id, char side, Quantity quantity,
              Price price) {
        begin('A', locate, ts);
        put(id, 8);
        body_ += side;
        put(quantity, 4);
        padded("X");
        put(static_cast<std::uint64_t>(price), 4);
        return end();
    }
    Feed& execute(InstrumentId locate, Timestamp ts, OrderId id, Quantity quantity) {
        begin('E', locate, ts);
        put(id, 8);
        put(quantity, 4);
        put(0, 8);
        return end();
    }
    Feed& cancel(InstrumentId locate, Timestamp ts, OrderId id, Quantity quantity) {
        begin('X', locate, ts);
        put(id, 8);
        put(quantity, 4);
        return end();
    }
    Feed& remove(InstrumentId locate, Timestamp ts, OrderId id) {
        begin('D', locate, ts);
        put(id, 8);
        return end();
    }
    Feed& replace(InstrumentId locate, Timestamp ts, OrderId id, OrderId new_id, Quantity quantity,
                  Price price) {
        begin('U', locate, ts);
        put(id, 8);
        put(new_id, 8);
        put(quantity, 4);
        put(static_cast<std::uint64_t>(price), 4);
        return end();
    }
    Feed& trade(InstrumentId locate, Timestamp ts, OrderId id) {
        begin('P', locate, ts);
        put(id, 8);
        body_ += 'B';
        put(100, 4);
        padded("X");
        put(1'000'000, 4);
        put(1, 8);
        return end();
    }
    const std::string& bytes() const { return bytes_; }

private:
    void put(std::uint64_t value, int size) {
        for (int i = size - 1; i >= 0; --i) body_ += static_cast<char>((value >> (8 * i)) & 0xFF);
    }
    void padded(std::string_view s) {
        body_ += s;
        body_.append(8 - s.size(), ' ');
    }
    void begin(char type, InstrumentId locate, Timestamp ts) {
        body_ = type;
        put(locate, 2);
        put(0, 2);
        put(ts, 6);
    }
    Feed& end() {
        bytes_ += static_cast<char>(body_.size() >> 8);
        bytes_ += static_cast<char>(body_.size() & 0xFF);
        bytes_ += body_;
        return *this;
    }

    std::string bytes_;
    std::string body_;
};

// Two instruments with a mix of valid and rejected events.
std::string randomStream(int events) {
    Feed feed;
    feed.directory(1, "AAPL").directory(2, "MSFT");
    std::mt19937 rng(7);
    OrderId next = 1;
    for (int i = 0; i < events; ++i) {
        const auto locate = static_cast<InstrumentId>(1 + rng() % 2);
        const Timestamp ts = 1000u + static_cast<unsigned>(i / 3);
        const OrderId known = 1 + rng() % next;
        const auto quantity = static_cast<Quantity>(rng() % 50);
        const Price price = 1'000'000 + 100 * static_cast<Price>(rng() % 21);
        switch (rng() % 8) {
            case 0: feed.execute(locate, ts, known, quantity); break;
            case 1: feed.cancel(locate, ts, known, quantity); break;
            case 2: feed.remove(locate, ts, known); break;
            case 3: feed.replace(locate, ts, known, next++, quantity, price); break;
            default: feed.add(locate, ts, next++, rng() % 2 ? 'B' : 'S', quantity, price);
        }
    }
    return feed.bytes();
}

constexpr auto kIgnore = [](const Event&, BookStatus, const auto&) {};

template <class Book>
std::vector<std::uint64_t> hashes(const ReplayEngine<Book>& engine) {
    std::vector<std::uint64_t> result;
    for (const InstrumentId i : {InstrumentId{1}, InstrumentId{2}})
        result.push_back(engine.book(i) ? stateHash(*engine.book(i)) : 0);
    return result;
}

template <class Book>
class Replay : public ::testing::Test {};
using Books = ::testing::Types<OrderBook, FastOrderBook>;
TYPED_TEST_SUITE(Replay, Books);

TYPED_TEST(Replay, KnownStreamEndState) {
    Feed feed;
    feed.directory(1, "AAPL")
        .add(1, 10, 1, 'B', 100, 999'900)
        .add(1, 10, 2, 'B', 50, 999'900)
        .add(1, 10, 3, 'S', 70, 1'000'100)
        .execute(1, 11, 1, 40)
        .cancel(1, 12, 3, 20)
        .replace(1, 13, 2, 4, 80, 999'800)
        .add(1, 14, 5, 'S', 10, 1'000'200)
        .remove(1, 15, 5);
    std::istringstream in(feed.bytes());
    ReplayEngine<TypeParam> engine(in);
    engine.run(kIgnore);

    const TypeParam& book = *engine.book(1);
    EXPECT_EQ(book.getBestBid(), (LevelView{999'900, 60, 1}));
    EXPECT_EQ(book.getBestAsk(), (LevelView{1'000'100, 50, 1}));
    EXPECT_EQ(book.findOrder(4), (Order{4, 13, 999'800, 80, Side::Buy}));
    EXPECT_EQ(book.orderCount(), 3u);
    EXPECT_TRUE(book.checkInvariants());
    EXPECT_EQ(engine.stats().messages, 9u);
    EXPECT_EQ(engine.stats().book_events, 8u);
    EXPECT_EQ(engine.stats().by_status[0], 8u);
    EXPECT_EQ(engine.stats().last_timestamp, 15u);
    EXPECT_FALSE(engine.truncated());
}

TYPED_TEST(Replay, EqualTimestampsKeepStreamOrder) {
    Feed feed;
    feed.add(1, 5, 9, 'B', 1, 100).add(1, 5, 3, 'B', 1, 100).add(1, 5, 6, 'B', 1, 100);
    std::istringstream in(feed.bytes());
    ReplayEngine<TypeParam> engine(in);
    engine.run(kIgnore);
    std::vector<OrderId> ids;
    engine.book(1)->forEachOrder(Side::Buy, [&](const Order& o) { ids.push_back(o.id); });
    EXPECT_EQ(ids, (std::vector<OrderId>{9, 3, 6}));
}

TYPED_TEST(Replay, InstrumentsAreSeparateAndFilterable) {
    Feed feed;
    feed.add(1, 1, 7, 'B', 5, 100)  // before the directory: filtered
        .directory(1, "AAPL")
        .directory(2, "MSFT")
        .add(1, 2, 1, 'B', 10, 100)
        .add(2, 3, 1, 'S', 20, 200);
    std::istringstream in(feed.bytes());
    ReplayEngine<TypeParam> all(in);
    all.run(kIgnore);
    EXPECT_EQ(all.book(1)->orderCount(), 2u);
    EXPECT_EQ(all.book(2)->orderCount(), 1u);
    EXPECT_EQ(all.book(3), nullptr);

    std::istringstream again(feed.bytes());
    ReplayEngine<TypeParam> one(again, {0.0, "AAPL"});
    one.run(kIgnore);
    EXPECT_EQ(one.book(1)->orderCount(), 1u);
    EXPECT_EQ(one.book(2), nullptr);
    EXPECT_EQ(one.stats().book_events, 1u);
    EXPECT_EQ(one.stats().filtered, 2u);
}

TYPED_TEST(Replay, TradesAndCrossesDoNotMatchAndRejectionsContinue) {
    Feed feed;
    feed.add(1, 1, 1, 'B', 10, 200)
        .add(1, 2, 2, 'S', 10, 100)  // crossed: both rest
        .trade(1, 3, 1)
        .add(1, 4, 1, 'B', 10, 200)
        .remove(1, 5, 99)
        .execute(1, 6, 1, 11)
        .add(1, 7, 3, 'B', 0, 200)
        .add(1, 8, 4, 'B', 1, 0)
        .add(1, 9, 5, 'B', 1, 150);
    std::istringstream in(feed.bytes());
    ReplayEngine<TypeParam> engine(in);
    engine.run(kIgnore);
    EXPECT_EQ(engine.book(1)->getBestBid(), (LevelView{200, 10, 1}));
    EXPECT_EQ(engine.book(1)->getBestAsk(), (LevelView{100, 10, 1}));
    EXPECT_EQ(engine.book(1)->orderCount(), 3u);
    EXPECT_EQ(engine.stats().by_status,
              (std::array<std::uint64_t, kBookStatusCount>{3, 1, 1, 2, 1}));
    EXPECT_EQ(engine.parser().stats().non_book, 1u);
}

TEST(ReplayDeterminism, RunsAndImplementationsAgree) {
    const std::string stream = randomStream(2000);
    std::istringstream a(stream), b(stream), c(stream), d(stream);
    ReplayEngine<OrderBook> first(a), second(b);
    ReplayEngine<FastOrderBook> third(c), fourth(d);
    first.run(kIgnore);
    second.run(kIgnore);
    third.run(kIgnore);
    fourth.run(kIgnore);
    EXPECT_EQ(hashes(first), hashes(second));
    EXPECT_EQ(hashes(third), hashes(fourth));
    EXPECT_EQ(hashes(first), hashes(third));
    EXPECT_EQ(first.stats(), third.stats());
}

TYPED_TEST(Replay, MaxEventsThenContinue) {
    const std::string stream = randomStream(300);
    std::istringstream a(stream), b(stream);
    ReplayEngine<TypeParam> whole(a), parts(b);
    whole.run(kIgnore);
    parts.run(kIgnore, 100);
    EXPECT_EQ(parts.stats().book_events, 100u);
    parts.run(kIgnore);
    EXPECT_EQ(parts.stats(), whole.stats());
    EXPECT_EQ(hashes(parts), hashes(whole));
}

TYPED_TEST(Replay, ResumeMatchesUninterruptedRun) {
    const std::string stream = randomStream(600);
    std::istringstream reference(stream);
    ReplayEngine<TypeParam> whole(reference, {0.0, "AAPL"});
    whole.run(kIgnore);

    for (std::uint64_t at = 0; at <= whole.stats().book_events + 1; at += 13) {
        std::istringstream a(stream), b(stream);
        std::stringstream checkpoint;
        ReplayEngine<TypeParam> first(a, {0.0, "AAPL"}), resumed(b, {0.0, "AAPL"});
        first.run(kIgnore, at);
        first.saveCheckpoint(checkpoint);
        resumed.run(kIgnore, 5);  // prior state must be replaced
        resumed.loadCheckpoint(checkpoint);
        EXPECT_EQ(resumed.stats(), first.stats());
        EXPECT_EQ(hashes(resumed), hashes(first));
        resumed.run(kIgnore);
        EXPECT_EQ(resumed.stats(), whole.stats()) << at;
        EXPECT_EQ(hashes(resumed), hashes(whole)) << at;
    }
}

TYPED_TEST(Replay, BadCheckpointsThrowAndLeaveEngineUnchanged) {
    const std::string stream = randomStream(100);
    std::istringstream a(stream), b(stream);
    ReplayEngine<TypeParam> source(a);
    source.run(kIgnore, 60);
    std::ostringstream out;
    source.saveCheckpoint(out);
    const std::string good = out.str();

    ReplayEngine<TypeParam> target(b);
    target.run(kIgnore, 20);
    const ReplayStats stats = target.stats();
    const auto state = hashes(target);
    const auto rejects = [&](const std::string& bytes) {
        std::istringstream in(bytes);
        EXPECT_THROW(target.loadCheckpoint(in), std::runtime_error);
        EXPECT_EQ(target.stats(), stats);
        EXPECT_EQ(hashes(target), state);
    };
    for (std::size_t size = 0; size < good.size(); ++size) rejects(good.substr(0, size));
    for (std::size_t i = 0; i < good.size(); ++i) {
        std::string bad = good;
        bad[i] = static_cast<char>(bad[i] ^ 0x80);
        rejects(bad);
    }
    rejects(good + "x");

    // A checkpoint for a different filter, or for a longer input.
    std::istringstream c(stream), d(stream.substr(0, 100)), in(good);
    ReplayEngine<TypeParam> filtered(c, {0.0, "AAPL"}), shorter(d);
    EXPECT_THROW(filtered.loadCheckpoint(in), std::runtime_error);
    in.clear();
    in.seekg(0);
    EXPECT_THROW(shorter.loadCheckpoint(in), std::runtime_error);

    // The failed loads did not disturb the stream position.
    std::istringstream e(stream);
    ReplayEngine<TypeParam> whole(e);
    whole.run(kIgnore);
    target.run(kIgnore);
    EXPECT_EQ(target.stats(), whole.stats());
}

TYPED_TEST(Replay, PacingFollowsTimestamps) {
    Feed feed;
    // 2 s of market time at 10x is 200 ms; the step backwards adds nothing.
    feed.add(1, 1'000'000'000, 1, 'B', 1, 100)
        .add(1, 3'000'000'000, 2, 'B', 1, 100)
        .add(1, 500'000'000, 3, 'B', 1, 100);
    std::istringstream in(feed.bytes());
    ReplayEngine<TypeParam> engine(in, {10.0, std::nullopt});
    const auto start = std::chrono::steady_clock::now();
    engine.run(kIgnore);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_GE(elapsed, std::chrono::milliseconds(200));
    EXPECT_LT(elapsed, std::chrono::milliseconds(900));
}

TEST(ReplayOptionsCheck, BadSpeedThrows) {
    std::istringstream in;
    EXPECT_THROW(ReplayEngine<OrderBook>(in, {-1.0, std::nullopt}), std::invalid_argument);
    EXPECT_THROW(ReplayEngine<OrderBook>(in, {std::numeric_limits<double>::quiet_NaN(), {}}),
                 std::invalid_argument);
}

}  // namespace
}  // namespace orderflow
