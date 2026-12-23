#include "orderflow/matching_engine.hpp"

#include <algorithm>

#include "orderflow/fast_order_book.hpp"
#include "orderflow/order_book.hpp"

namespace orderflow {
namespace {

ExecutionReport rejected(BookStatus reason, Quantity quantity) {
    return {OrderStatus::Rejected, reason, 0, quantity, {}};
}

}  // namespace

std::int64_t ExecutionReport::notional() const {
    std::int64_t total = 0;
    for (const Fill& fill : fills) total += fill.price * std::int64_t{fill.quantity};
    return total;
}

std::optional<double> ExecutionReport::averagePrice() const {
    if (filled == 0) return std::nullopt;
    return static_cast<double>(notional()) / filled;
}

std::optional<double> ExecutionEstimate::averagePrice() const {
    if (filled == 0) return std::nullopt;
    return static_cast<double>(notional) / static_cast<double>(filled);
}

template <OrderBookLike Book>
ExecutionReport MatchingEngine<Book>::submitLimit(const Order& order) {
    if (order.quantity == 0) return rejected(BookStatus::InvalidQuantity, order.quantity);
    if (order.price <= 0) return rejected(BookStatus::InvalidPrice, order.quantity);
    if (book_.findOrder(order.id)) return rejected(BookStatus::DuplicateOrderId, order.quantity);

    ExecutionReport report{OrderStatus::Filled, BookStatus::Ok, 0, order.quantity, {}};
    match(report, order.id, order.side, order.price, order.timestamp);
    if (report.remaining != 0) {
        book_.addOrder(Order{order.id, order.timestamp, order.price, report.remaining, order.side});
        report.status = OrderStatus::Resting;
    }
    return report;
}

template <OrderBookLike Book>
ExecutionReport MatchingEngine<Book>::submitMarket(OrderId id, Side side, Quantity quantity,
                                                   Timestamp timestamp) {
    if (quantity == 0) return rejected(BookStatus::InvalidQuantity, quantity);
    if (book_.findOrder(id)) return rejected(BookStatus::DuplicateOrderId, quantity);

    ExecutionReport report{OrderStatus::Filled, BookStatus::Ok, 0, quantity, {}};
    match(report, id, side, std::nullopt, timestamp);
    if (report.remaining != 0) report.status = OrderStatus::Cancelled;
    return report;
}

template <OrderBookLike Book>
void MatchingEngine<Book>::match(ExecutionReport& report, OrderId taker, Side side,
                                 std::optional<Price> limit, Timestamp timestamp) {
    while (report.remaining != 0) {
        const std::optional<Order> maker = book_.bestOrder(opposite(side));
        if (!maker) break;
        if (limit && (side == Side::Buy ? maker->price > *limit : maker->price < *limit)) break;

        const Quantity quantity = std::min(report.remaining, maker->quantity);
        book_.executeOrder(maker->id, quantity);
        report.fills.push_back({maker->id, taker, maker->price, quantity, timestamp});
        report.filled += quantity;
        report.remaining -= quantity;
    }
}

template <OrderBookLike Book>
ExecutionEstimate estimateMarketOrder(const Book& book, Side side, std::uint64_t quantity) {
    // Fetch depth in growing chunks so a small order does not walk the whole book.
    for (std::size_t max_levels = 8;; max_levels *= 4) {
        const std::vector<LevelView> depth = book.getMarketDepth(opposite(side), max_levels);
        ExecutionEstimate estimate;
        for (const LevelView& level : depth) {
            if (estimate.filled == quantity) break;
            const std::uint64_t taken = std::min(level.quantity, quantity - estimate.filled);
            estimate.filled += taken;
            estimate.notional += level.price * static_cast<std::int64_t>(taken);
            ++estimate.levels;
        }
        if (estimate.filled == quantity || depth.size() < max_levels) return estimate;
    }
}

template class MatchingEngine<OrderBook>;
template class MatchingEngine<FastOrderBook>;
template ExecutionEstimate estimateMarketOrder(const OrderBook&, Side, std::uint64_t);
template ExecutionEstimate estimateMarketOrder(const FastOrderBook&, Side, std::uint64_t);

}  // namespace orderflow
