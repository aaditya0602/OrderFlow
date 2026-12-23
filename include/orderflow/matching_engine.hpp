#pragma once

#include "orderflow/book_common.hpp"

namespace orderflow {

struct Fill {
    OrderId maker_id{};
    OrderId taker_id{};
    Price price{};  // the resting order's price
    Quantity quantity{};
    Timestamp timestamp{};

    friend bool operator==(const Fill&, const Fill&) = default;
};

enum class OrderStatus : std::uint8_t {
    Filled,     // nothing left
    Resting,    // limit remainder is in the book (possibly after partial fills)
    Cancelled,  // market remainder dropped for lack of liquidity
    Rejected,   // invalid; no state change, see reason
};

struct ExecutionReport {
    OrderStatus status{};
    BookStatus reason{BookStatus::Ok};
    Quantity filled{};
    Quantity remaining{};
    std::vector<Fill> fills;

    std::int64_t notional() const;               // sum of price * quantity, in price units
    std::optional<double> averagePrice() const;  // price units; nullopt with no fills
};

// Simplified exchange: price-time priority, trades at the maker's price, no fees,
// no hidden orders, no self-trade prevention. This generates hypothetical
// executions and must never be fed a recorded stream; use applyEvent for that.
//
// Validation order for submitLimit/submitMarket matches OrderBook::addOrder
// (price is not checked for market orders).
template <OrderBookLike Book>
class MatchingEngine {
public:
    ExecutionReport submitLimit(const Order& order);
    ExecutionReport submitMarket(OrderId id, Side side, Quantity quantity, Timestamp timestamp);
    BookStatus cancel(OrderId id) { return book_.deleteOrder(id); }

    const Book& book() const { return book_; }

private:
    void match(ExecutionReport& report, OrderId taker, Side side, std::optional<Price> limit,
               Timestamp timestamp);

    Book book_;
};

struct ExecutionEstimate {
    std::uint64_t filled{};
    std::int64_t notional{};
    std::size_t levels{};  // price levels touched

    std::optional<double> averagePrice() const;
};

// Cost of a hypothetical market order against the displayed depth. Read-only, so
// it is safe to call on a book being reconstructed from recorded data.
template <OrderBookLike Book>
ExecutionEstimate estimateMarketOrder(const Book& book, Side side, std::uint64_t quantity);

}  // namespace orderflow
