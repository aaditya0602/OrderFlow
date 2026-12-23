#pragma once

#include <functional>
#include <list>
#include <map>
#include <unordered_map>

#include "orderflow/book_common.hpp"

namespace orderflow {

// Baseline book: std::map of price levels, std::list FIFO per level, and an
// id index holding list iterators so no operation scans the book.
class OrderBook {
public:
    // Move-only: a copied index would still point into the original's lists.
    OrderBook() = default;
    OrderBook(OrderBook&&) = default;
    OrderBook& operator=(OrderBook&&) = default;

    BookStatus addOrder(const Order& order);
    BookStatus cancelOrder(OrderId id, Quantity quantity);
    BookStatus deleteOrder(OrderId id);
    BookStatus executeOrder(OrderId id, Quantity quantity);
    BookStatus replaceOrder(OrderId id, OrderId new_id, Price price, Quantity quantity,
                            Timestamp timestamp);

    std::optional<LevelView> getBestBid() const;
    std::optional<LevelView> getBestAsk() const;
    std::optional<Price> getSpread() const;  // nullopt when a side is empty
    std::vector<LevelView> getMarketDepth(Side side, std::size_t max_levels) const;

    std::optional<Order> findOrder(OrderId id) const;
    std::optional<Order> bestOrder(Side side) const;
    std::size_t orderCount() const { return index_.size(); }
    std::size_t levelCount(Side side) const {
        return side == Side::Buy ? bids_.size() : asks_.size();
    }

    // Recomputes every aggregate from scratch; O(n), for tests.
    bool checkInvariants() const;

    template <class Fn>
    void forEachOrder(Side side, Fn&& fn) const {
        const auto visit = [&fn](const auto& levels) {
            for (const auto& [price, level] : levels)
                for (const Order& order : level.orders) fn(order);
        };
        side == Side::Buy ? visit(bids_) : visit(asks_);
    }

private:
    struct Level {
        std::uint64_t quantity{};
        std::list<Order> orders;
    };
    using Bids = std::map<Price, Level, std::greater<>>;
    using Asks = std::map<Price, Level>;
    using Index = std::unordered_map<OrderId, std::list<Order>::iterator>;

    BookStatus reduceOrder(OrderId id, Quantity quantity);
    void reduceEntry(Index::iterator entry, Quantity quantity);

    Bids bids_;
    Asks asks_;
    Index index_;
};

static_assert(OrderBookLike<OrderBook>);

}  // namespace orderflow
