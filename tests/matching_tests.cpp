#include <gtest/gtest.h>

#include <random>

#include "orderflow/fast_order_book.hpp"
#include "orderflow/matching_engine.hpp"
#include "orderflow/order_book.hpp"

namespace orderflow {
namespace {

template <class Book>
class Matching : public testing::Test {
protected:
    MatchingEngine<Book> engine;
};
using Books = testing::Types<OrderBook, FastOrderBook>;
TYPED_TEST_SUITE(Matching, Books);

Order buy(OrderId id, Price price, Quantity quantity) {
    return {id, id, price, quantity, Side::Buy};
}
Order sell(OrderId id, Price price, Quantity quantity) {
    return {id, id, price, quantity, Side::Sell};
}

TYPED_TEST(Matching, WorkedExample) {
    auto& engine = this->engine;
    engine.submitLimit(sell(1, 1'000'300, 300));
    engine.submitLimit(sell(2, 1'000'500, 450));

    const ExecutionEstimate estimate = estimateMarketOrder(engine.book(), Side::Buy, 450);
    EXPECT_EQ(estimate.filled, 450u);
    EXPECT_EQ(estimate.notional, 450'165'000);
    EXPECT_EQ(estimate.levels, 2u);

    const ExecutionReport report = engine.submitMarket(3, Side::Buy, 450, 7);
    EXPECT_EQ(report.status, OrderStatus::Filled);
    EXPECT_EQ(report.fills,
              (std::vector<Fill>{{1, 3, 1'000'300, 300, 7}, {2, 3, 1'000'500, 150, 7}}));
    EXPECT_EQ(report.notional(), 450'165'000);  // $45,016.50
    EXPECT_NEAR(*report.averagePrice() / kPriceScale, 100.0367, 0.00005);
    EXPECT_EQ(engine.book().getBestAsk(), (LevelView{1'000'500, 300, 1}));
}

TYPED_TEST(Matching, PriceThenTimePriority) {
    auto& engine = this->engine;
    engine.submitLimit(buy(1, 99, 10));
    engine.submitLimit(buy(2, 100, 10));
    engine.submitLimit(buy(3, 100, 10));

    const ExecutionReport report = engine.submitLimit(sell(4, 99, 25));
    EXPECT_EQ(report.status, OrderStatus::Filled);
    EXPECT_EQ(report.fills,
              (std::vector<Fill>{{2, 4, 100, 10, 4}, {3, 4, 100, 10, 4}, {1, 4, 99, 5, 4}}));
    EXPECT_FALSE(engine.book().findOrder(4));
    EXPECT_EQ(engine.book().findOrder(1), buy(1, 99, 5));
}

TYPED_TEST(Matching, LimitNeverTradesThroughAndRestsRemainder) {
    auto& engine = this->engine;
    engine.submitLimit(sell(1, 100, 10));
    engine.submitLimit(sell(2, 102, 10));

    const ExecutionReport report = engine.submitLimit(buy(3, 101, 25));
    EXPECT_EQ(report.status, OrderStatus::Resting);
    EXPECT_EQ(report.filled, 10u);
    EXPECT_EQ(report.remaining, 15u);
    EXPECT_EQ(report.fills, (std::vector<Fill>{{1, 3, 100, 10, 3}}));
    EXPECT_EQ(engine.book().findOrder(3), buy(3, 101, 15));
    EXPECT_EQ(engine.book().getSpread(), 1);
}

TYPED_TEST(Matching, RemainderRestsBehindExistingOrders) {
    auto& engine = this->engine;
    engine.submitLimit(buy(1, 100, 10));
    engine.submitLimit(buy(2, 100, 10));
    EXPECT_EQ(engine.book().bestOrder(Side::Buy)->id, 1u);
    EXPECT_EQ(engine.submitLimit(sell(3, 100, 10)).fills.at(0).maker_id, 1u);
}

TYPED_TEST(Matching, MarketWithInsufficientLiquidityIsCancelled) {
    auto& engine = this->engine;
    EXPECT_EQ(engine.submitMarket(1, Side::Sell, 5, 0).status, OrderStatus::Cancelled);
    engine.submitLimit(buy(2, 100, 10));
    engine.submitLimit(buy(3, 90, 10));

    const ExecutionReport report = engine.submitMarket(4, Side::Sell, 25, 0);
    EXPECT_EQ(report.status, OrderStatus::Cancelled);
    EXPECT_EQ(report.filled, 20u);
    EXPECT_EQ(report.remaining, 5u);
    EXPECT_EQ(report.fills.size(), 2u);
    EXPECT_EQ(engine.book().orderCount(), 0u);
}

TYPED_TEST(Matching, Rejects) {
    auto& engine = this->engine;
    engine.submitLimit(sell(1, 100, 10));
    const std::uint64_t before = stateHash(engine.book());
    const auto expectRejected = [](const ExecutionReport& report, BookStatus reason,
                                   Quantity quantity) {
        EXPECT_EQ(report.status, OrderStatus::Rejected);
        EXPECT_EQ(report.reason, reason);
        EXPECT_EQ(report.filled, 0u);
        EXPECT_EQ(report.remaining, quantity);
        EXPECT_TRUE(report.fills.empty());
        EXPECT_FALSE(report.averagePrice());
    };
    expectRejected(engine.submitLimit(buy(1, 0, 0)), BookStatus::InvalidQuantity, 0);
    expectRejected(engine.submitLimit(buy(1, 0, 5)), BookStatus::InvalidPrice, 5);
    expectRejected(engine.submitLimit(buy(1, 100, 5)), BookStatus::DuplicateOrderId, 5);
    expectRejected(engine.submitMarket(1, Side::Buy, 0, 0), BookStatus::InvalidQuantity, 0);
    expectRejected(engine.submitMarket(1, Side::Buy, 5, 0), BookStatus::DuplicateOrderId, 5);
    EXPECT_EQ(stateHash(engine.book()), before);
}

TYPED_TEST(Matching, Cancel) {
    auto& engine = this->engine;
    engine.submitLimit(sell(1, 100, 10));
    EXPECT_EQ(engine.cancel(1), BookStatus::Ok);
    EXPECT_EQ(engine.cancel(1), BookStatus::UnknownOrderId);
    EXPECT_EQ(engine.book().orderCount(), 0u);
}

TYPED_TEST(Matching, EstimateWalksDeepBooksWithoutMutating) {
    auto& engine = this->engine;
    for (OrderId id = 1; id <= 100; ++id)
        engine.submitLimit(sell(id, static_cast<Price>(100 + id), 2));
    const std::uint64_t before = stateHash(engine.book());

    const ExecutionEstimate partial = estimateMarketOrder(engine.book(), Side::Buy, 101);
    EXPECT_EQ(partial.filled, 101u);
    EXPECT_EQ(partial.levels, 51u);
    const ExecutionEstimate all = estimateMarketOrder(engine.book(), Side::Buy, 1'000);
    EXPECT_EQ(all.filled, 200u);
    EXPECT_EQ(all.levels, 100u);
    const ExecutionEstimate none = estimateMarketOrder(engine.book(), Side::Sell, 10);
    EXPECT_EQ(none.filled, 0u);
    EXPECT_FALSE(none.averagePrice());
    EXPECT_EQ(estimateMarketOrder(engine.book(), Side::Buy, 0).levels, 0u);
    EXPECT_EQ(stateHash(engine.book()), before);
}

TYPED_TEST(Matching, RandomizedConservationAndNeverCrossed) {
    std::mt19937_64 rng(7);
    const auto pick = [&rng](std::uint64_t bound) { return rng() % bound; };
    auto& engine = this->engine;
    std::uint64_t resting = 0;  // expected total quantity in the book

    for (OrderId id = 1; id <= 30'000; ++id) {
        const Side side = pick(2) ? Side::Buy : Side::Sell;
        const auto quantity = static_cast<Quantity>(1 + pick(100));
        const auto price = static_cast<Price>(95 + pick(11));

        if (pick(5) == 0) {
            const OrderId victim = 1 + pick(id);
            const auto order = engine.book().findOrder(victim);
            if (engine.cancel(victim) == BookStatus::Ok) resting -= order->quantity;
        }
        const bool market = pick(10) == 0;
        const std::uint64_t available = estimateMarketOrder(engine.book(), side, quantity).filled;
        const ExecutionReport report = market ? engine.submitMarket(id, side, quantity, id)
                                              : engine.submitLimit({id, id, price, quantity, side});

        std::uint64_t traded = 0;
        for (const Fill& fill : report.fills) {
            traded += fill.quantity;
            if (!market) {
                ASSERT_TRUE(side == Side::Buy ? fill.price <= price : fill.price >= price);
            }
        }
        ASSERT_EQ(traded, report.filled);
        ASSERT_EQ(report.filled + report.remaining, quantity);
        if (market) {
            ASSERT_EQ(report.filled, available);
        }
        resting -= traded;
        if (report.status == OrderStatus::Resting) resting += report.remaining;

        const auto spread = engine.book().getSpread();
        ASSERT_TRUE(!spread || *spread > 0);
        if (id % 500 == 0) {
            std::uint64_t total = 0;
            for (const Side s : {Side::Buy, Side::Sell})
                engine.book().forEachOrder(s, [&](const Order& o) { total += o.quantity; });
            ASSERT_EQ(total, resting);
            ASSERT_TRUE(engine.book().checkInvariants());
        }
    }
}

}  // namespace
}  // namespace orderflow
