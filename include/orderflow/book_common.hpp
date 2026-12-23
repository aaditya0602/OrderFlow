#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "orderflow/event.hpp"
#include "orderflow/order.hpp"

namespace orderflow {

// Outcome of a book mutation. Anything but Ok leaves the book untouched.
//
// Checks run in this order, and every implementation (including the Python
// reference) must report the first failure:
//   add             quantity == 0 -> InvalidQuantity; price <= 0 -> InvalidPrice;
//                   id already active -> DuplicateOrderId
//   cancel/execute  id not active -> UnknownOrderId;
//                   quantity == 0 or > outstanding -> InvalidQuantity
//   delete          id not active -> UnknownOrderId
//   replace         id not active -> UnknownOrderId; quantity == 0 -> InvalidQuantity;
//                   price <= 0 -> InvalidPrice;
//                   new_id != id and new_id active -> DuplicateOrderId
enum class BookStatus : std::uint8_t {
    Ok,
    DuplicateOrderId,
    UnknownOrderId,
    InvalidQuantity,
    InvalidPrice,
};
inline constexpr std::size_t kBookStatusCount = 5;

constexpr std::string_view toString(BookStatus status) {
    switch (status) {
        case BookStatus::Ok: return "ok";
        case BookStatus::DuplicateOrderId: return "duplicate_order_id";
        case BookStatus::UnknownOrderId: return "unknown_order_id";
        case BookStatus::InvalidQuantity: return "invalid_quantity";
        case BookStatus::InvalidPrice: return "invalid_price";
    }
    return "?";
}

struct LevelView {
    Price price{};
    std::uint64_t quantity{};
    std::uint32_t order_count{};

    friend bool operator==(const LevelView&, const LevelView&) = default;
};

// What replay, matching and the benchmarks require of a book.
//
// forEachOrder visits one side from best to worst price, FIFO within a price.
// bestOrder is the order with top price-time priority on a side.
template <class B>
concept OrderBookLike = requires(B book, const B& view, const Order& order, OrderId id,
                                 Quantity quantity, Price price, Timestamp ts, Side side) {
    { book.addOrder(order) } -> std::same_as<BookStatus>;
    { book.cancelOrder(id, quantity) } -> std::same_as<BookStatus>;
    { book.deleteOrder(id) } -> std::same_as<BookStatus>;
    { book.executeOrder(id, quantity) } -> std::same_as<BookStatus>;
    { book.replaceOrder(id, id, price, quantity, ts) } -> std::same_as<BookStatus>;
    { view.getBestBid() } -> std::same_as<std::optional<LevelView>>;
    { view.getBestAsk() } -> std::same_as<std::optional<LevelView>>;
    { view.getSpread() } -> std::same_as<std::optional<Price>>;
    { view.getMarketDepth(side, std::size_t{}) } -> std::same_as<std::vector<LevelView>>;
    { view.findOrder(id) } -> std::same_as<std::optional<Order>>;
    { view.bestOrder(side) } -> std::same_as<std::optional<Order>>;
    { view.orderCount() } -> std::same_as<std::size_t>;
    { view.levelCount(side) } -> std::same_as<std::size_t>;
    { view.checkInvariants() } -> std::same_as<bool>;
    view.forEachOrder(side, [](const Order&) {});
};

// Applies a historical event exactly as reported. Never matches: an Add that
// crosses the spread simply rests, because the feed reports its own executions.
template <OrderBookLike Book>
BookStatus applyEvent(Book& book, const Event& e) {
    switch (e.type) {
        case EventType::Add:
            return book.addOrder(Order{e.id, e.timestamp, e.price, e.quantity, e.side});
        case EventType::Cancel: return book.cancelOrder(e.id, e.quantity);
        case EventType::Delete: return book.deleteOrder(e.id);
        case EventType::Execute: return book.executeOrder(e.id, e.quantity);
        case EventType::Replace:
            return book.replaceOrder(e.id, e.new_id, e.price, e.quantity, e.timestamp);
    }
    return BookStatus::UnknownOrderId;
}

// Canonical digest of the full book state, used to compare implementations.
//
// 64-bit FNV-1a over little-endian bytes. For bids and then asks: the number of
// orders on the side (u64), then per order in forEachOrder order: price (i64),
// id (u64), quantity (u64). Timestamps are excluded.
template <OrderBookLike Book>
std::uint64_t stateHash(const Book& book) {
    std::uint64_t hash = 14695981039346656037ULL;
    const auto mix = [&hash](std::uint64_t word) {
        for (int i = 0; i < 8; ++i) {
            hash = (hash ^ (word & 0xFF)) * 1099511628211ULL;
            word >>= 8;
        }
    };
    for (const Side side : {Side::Buy, Side::Sell}) {
        std::uint64_t count = 0;
        book.forEachOrder(side, [&count](const Order&) { ++count; });
        mix(count);
        book.forEachOrder(side, [&mix](const Order& o) {
            mix(static_cast<std::uint64_t>(o.price));
            mix(o.id);
            mix(o.quantity);
        });
    }
    return hash;
}

}  // namespace orderflow
