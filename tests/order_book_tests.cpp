#include <gtest/gtest.h>

#include <random>

#include "orderflow/order_book.hpp"

namespace orderflow {
namespace {

using enum BookStatus;

Order buy(OrderId id, Price price, Quantity quantity) {
    return {id, id, price, quantity, Side::Buy};
}
Order sell(OrderId id, Price price, Quantity quantity) {
    return {id, id, price, quantity, Side::Sell};
}

std::vector<OrderId> ids(const OrderBook& book, Side side) {
    std::vector<OrderId> result;
    book.forEachOrder(side, [&](const Order& o) { result.push_back(o.id); });
    return result;
}

// Three bids queued at 100, one at 99; one ask at 101.
OrderBook sample() {
    OrderBook book;
    for (const Order& o :
         {buy(1, 100, 10), buy(2, 100, 20), buy(3, 100, 30), buy(4, 99, 40), sell(5, 101, 50)})
        EXPECT_EQ(book.addOrder(o), Ok);
    return book;
}

TEST(OrderBook, EmptyBook) {
    const OrderBook book;
    EXPECT_FALSE(book.getBestBid());
    EXPECT_FALSE(book.getBestAsk());
    EXPECT_FALSE(book.getSpread());
    EXPECT_FALSE(book.bestOrder(Side::Buy));
    EXPECT_FALSE(book.bestOrder(Side::Sell));
    EXPECT_FALSE(book.findOrder(1));
    EXPECT_TRUE(book.getMarketDepth(Side::Buy, 5).empty());
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, LevelAggregatesAndFifo) {
    const OrderBook book = sample();
    EXPECT_EQ(book.getBestBid(), (LevelView{100, 60, 3}));
    EXPECT_EQ(book.getBestAsk(), (LevelView{101, 50, 1}));
    EXPECT_EQ(book.getSpread(), 1);
    EXPECT_EQ(ids(book, Side::Buy), (std::vector<OrderId>{1, 2, 3, 4}));
    EXPECT_EQ(book.bestOrder(Side::Buy), buy(1, 100, 10));
    EXPECT_EQ(book.findOrder(4), buy(4, 99, 40));
    EXPECT_EQ(book.orderCount(), 5u);
    EXPECT_EQ(book.levelCount(Side::Buy), 2u);
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, OneSidedBookHasNoSpread) {
    OrderBook book;
    book.addOrder(buy(1, 100, 1));
    EXPECT_FALSE(book.getSpread());
}

TEST(OrderBook, PartialCancelKeepsPriority) {
    OrderBook book = sample();
    EXPECT_EQ(book.cancelOrder(1, 4), Ok);
    EXPECT_EQ(book.bestOrder(Side::Buy), buy(1, 100, 6));
    EXPECT_EQ(book.getBestBid(), (LevelView{100, 56, 3}));
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, FullReductionRemovesOrder) {
    OrderBook book = sample();
    EXPECT_EQ(book.cancelOrder(2, 20), Ok);
    EXPECT_EQ(book.executeOrder(1, 5), Ok);
    EXPECT_EQ(book.executeOrder(1, 5), Ok);
    EXPECT_EQ(ids(book, Side::Buy), (std::vector<OrderId>{3, 4}));
    EXPECT_EQ(book.getBestBid(), (LevelView{100, 30, 1}));
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, EmptiedLevelIsRemoved) {
    OrderBook book = sample();
    EXPECT_EQ(book.deleteOrder(5), Ok);
    EXPECT_FALSE(book.getBestAsk());
    EXPECT_EQ(book.levelCount(Side::Sell), 0u);
    for (const OrderId id : {1u, 2u, 3u}) EXPECT_EQ(book.deleteOrder(id), Ok);
    EXPECT_EQ(book.getBestBid(), (LevelView{99, 40, 1}));
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, ReplaceChangesPriceAndKeepsSide) {
    OrderBook book = sample();
    EXPECT_EQ(book.replaceOrder(5, 6, 102, 7, 99), Ok);
    EXPECT_FALSE(book.findOrder(5));
    EXPECT_EQ(book.findOrder(6), (Order{6, 99, 102, 7, Side::Sell}));
    EXPECT_EQ(book.levelCount(Side::Sell), 1u);
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, ReplaceAtSamePriceLosesPriority) {
    OrderBook book = sample();
    EXPECT_EQ(book.replaceOrder(1, 7, 100, 10, 99), Ok);
    EXPECT_EQ(ids(book, Side::Buy), (std::vector<OrderId>{2, 3, 7, 4}));
}

TEST(OrderBook, ReplaceMayReuseItsOwnId) {
    OrderBook book = sample();
    EXPECT_EQ(book.replaceOrder(1, 1, 100, 15, 99), Ok);
    EXPECT_EQ(ids(book, Side::Buy), (std::vector<OrderId>{2, 3, 1, 4}));
    EXPECT_EQ(book.getBestBid(), (LevelView{100, 65, 3}));
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, RejectionsReportFirstFailureAndChangeNothing) {
    OrderBook book = sample();
    const std::uint64_t before = stateHash(book);

    EXPECT_EQ(book.addOrder(buy(1, 0, 0)), InvalidQuantity);
    EXPECT_EQ(book.addOrder(buy(1, 0, 1)), InvalidPrice);
    EXPECT_EQ(book.addOrder(buy(9, -1, 1)), InvalidPrice);
    EXPECT_EQ(book.addOrder(sell(1, 105, 1)), DuplicateOrderId);
    EXPECT_EQ(book.cancelOrder(9, 0), UnknownOrderId);
    EXPECT_EQ(book.cancelOrder(1, 0), InvalidQuantity);
    EXPECT_EQ(book.cancelOrder(1, 11), InvalidQuantity);
    EXPECT_EQ(book.executeOrder(9, 1), UnknownOrderId);
    EXPECT_EQ(book.executeOrder(1, 0), InvalidQuantity);
    EXPECT_EQ(book.executeOrder(1, 11), InvalidQuantity);
    EXPECT_EQ(book.deleteOrder(9), UnknownOrderId);
    EXPECT_EQ(book.replaceOrder(9, 1, 0, 0, 0), UnknownOrderId);
    EXPECT_EQ(book.replaceOrder(1, 2, 0, 0, 0), InvalidQuantity);
    EXPECT_EQ(book.replaceOrder(1, 2, 0, 1, 0), InvalidPrice);
    EXPECT_EQ(book.replaceOrder(1, 2, 100, 1, 0), DuplicateOrderId);

    EXPECT_EQ(stateHash(book), before);
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, DepthIsBestFirstAndTruncated) {
    OrderBook book;
    OrderId id = 0;
    for (const Price price : {103, 101, 102}) book.addOrder(sell(++id, price, 1));
    for (const Price price : {98, 100, 99}) book.addOrder(buy(++id, price, 1));

    EXPECT_EQ(book.getMarketDepth(Side::Sell, 2),
              (std::vector<LevelView>{{101, 1, 1}, {102, 1, 1}}));
    EXPECT_EQ(book.getMarketDepth(Side::Buy, 10),
              (std::vector<LevelView>{{100, 1, 1}, {99, 1, 1}, {98, 1, 1}}));
    EXPECT_TRUE(book.getMarketDepth(Side::Buy, 0).empty());
}

TEST(OrderBook, MovesButDoesNotCopy) {
    static_assert(!std::is_copy_constructible_v<OrderBook>);
    OrderBook source = sample();
    OrderBook book = std::move(source);
    EXPECT_TRUE(book.checkInvariants());
    EXPECT_EQ(book.deleteOrder(1), Ok);
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, CrossedBookIsLegal) {
    OrderBook book;
    EXPECT_EQ(book.addOrder(sell(1, 100, 5)), Ok);
    EXPECT_EQ(book.addOrder(buy(2, 101, 5)), Ok);
    EXPECT_EQ(book.getSpread(), -1);
    EXPECT_EQ(book.orderCount(), 2u);
    EXPECT_TRUE(book.checkInvariants());
}

TEST(OrderBook, RandomizedOperationsKeepInvariants) {
    std::mt19937_64 rng(42);
    const auto pick = [&rng](std::uint64_t bound) { return rng() % bound; };
    OrderBook book;
    OrderId next_id = 1;
    const auto anyId = [&] { return 1 + pick(next_id); };  // includes dead and unused ids

    for (int i = 0; i < 40'000; ++i) {
        const std::uint64_t before_count = book.orderCount();
        const auto quantity = static_cast<Quantity>(pick(50));
        const auto price = static_cast<Price>(90 + pick(20));
        BookStatus status{};
        switch (pick(6)) {
            case 0:
            case 1:
                status = book.addOrder(
                    {next_id++, 0, price, quantity, pick(2) ? Side::Buy : Side::Sell});
                break;
            case 2: status = book.cancelOrder(anyId(), quantity); break;
            case 3: status = book.executeOrder(anyId(), quantity); break;
            case 4: status = book.deleteOrder(anyId()); break;
            default: status = book.replaceOrder(anyId(), next_id++, price, quantity, 0); break;
        }
        if (status != Ok) {
            ASSERT_EQ(book.orderCount(), before_count);
        }
        if (i % 500 == 0) {
            ASSERT_TRUE(book.checkInvariants()) << "operation " << i;
        }
    }
    EXPECT_GT(book.orderCount(), 0u);
    EXPECT_TRUE(book.checkInvariants());
}

}  // namespace
}  // namespace orderflow
