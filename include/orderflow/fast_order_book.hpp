#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "orderflow/book_common.hpp"

namespace orderflow {

// Same semantics as OrderBook, laid out for cache locality and no steady-state
// allocation. Everything lives in flat vectors and refers to other parts by
// 32-bit index:
//
//   slots_    open-addressing hash index, order id -> node
//   nodes_    order pool; nodes at one price form a doubly linked FIFO
//   levels_   price level pool: aggregates plus the ends of the FIFO
//   ladders_  per side, levels sorted worst to best, so activity near the touch
//             only moves the last few entries
//
// A node knows its level, so cancels and executions never search by price. The
// ladder is searched when an order is added and when a level disappears.
//
// Costs: adding or removing a price level far from the touch shifts every better
// level, O(levels). Exceeding the expected order count doubles the pool and
// rebuilds the index, O(orders).
class FastOrderBook {
public:
    static constexpr std::size_t kDefaultExpectedOrders = 256;

    // Room for `expected_orders` simultaneously active orders is allocated and
    // touched here, so no growth happens until that number is exceeded.
    explicit FastOrderBook(std::size_t expected_orders = kDefaultExpectedOrders);

    BookStatus addOrder(const Order& order);
    BookStatus cancelOrder(OrderId id, Quantity quantity) { return reduceOrder(id, quantity); }
    BookStatus deleteOrder(OrderId id);
    BookStatus executeOrder(OrderId id, Quantity quantity) { return reduceOrder(id, quantity); }
    BookStatus replaceOrder(OrderId id, OrderId new_id, Price price, Quantity quantity,
                            Timestamp timestamp);

    std::optional<LevelView> getBestBid() const { return bestLevel(Side::Buy); }
    std::optional<LevelView> getBestAsk() const { return bestLevel(Side::Sell); }
    std::optional<Price> getSpread() const;  // nullopt when a side is empty
    std::vector<LevelView> getMarketDepth(Side side, std::size_t max_levels) const;

    std::optional<Order> findOrder(OrderId id) const;
    std::optional<Order> bestOrder(Side side) const;
    std::size_t orderCount() const { return order_count_; }
    std::size_t levelCount(Side side) const { return ladder(side).size(); }

    // Loads what `e` will touch into the cache, without changing the book. Each
    // stage reads what the one before it requested, so call stages 0 to
    // kPrefetchStages - 1 in order, with other work in between. Events applied in the
    // meantime can only make the guess useless, not wrong. `hint` carries what was
    // found from one stage to the next.
    static constexpr int kPrefetchStages = 4;
    void prefetch(const Event& e, int stage, std::uint32_t& hint) const;

    // Active orders the book can hold before it has to grow.
    std::size_t capacity() const { return nodes_.size(); }

    // Recomputes every aggregate from scratch and checks all links; O(n), for tests.
    bool checkInvariants() const;

    template <class Fn>
    void forEachOrder(Side side, Fn&& fn) const {
        const Ladder& rungs = ladder(side);
        for (auto rung = rungs.rbegin(); rung != rungs.rend(); ++rung)
            for (Index n = levels_[rung->level].head; n != kNil; n = nodes_[n].next)
                fn(toOrder(nodes_[n]));
    }

    // The high bits select the slot. Public so tests can construct collisions.
    static constexpr std::uint32_t hashId(OrderId id) {
        return static_cast<std::uint32_t>(((id ^ (id >> 32)) * 0x9E3779B97F4A7C15ULL) >> 32);
    }

private:
    using Index = std::uint32_t;
    static constexpr Index kNil = 0xFFFF'FFFF;

    // Price and side are stored once, in the level. Free nodes are chained by `next`.
    struct Node {
        OrderId id{};
        Timestamp timestamp{};
        Quantity quantity{};
        Index level{kNil};
        Index prev{kNil};
        Index next{kNil};
    };
    static_assert(sizeof(Node) == 32);

    // Free levels are chained by `head`.
    struct Level {
        Price price{};
        std::uint64_t quantity{};
        std::uint32_t order_count{};
        Index head{kNil};
        Index tail{kNil};
        Side side{};
    };

    // `rank` grows towards the touch on both sides: price for bids, -price for asks.
    struct Rung {
        Price rank{};
        Index level{};
    };
    using Ladder = std::vector<Rung>;

    // The full 32-bit hash filters mismatches and gives the home slot without
    // visiting the node.
    struct Slot {
        std::uint32_t hash{};
        Index node{kNil};
    };

    static Price rankOf(Side side, Price price) { return side == Side::Buy ? price : -price; }

    Ladder& ladder(Side side) { return ladders_[static_cast<std::size_t>(side)]; }
    const Ladder& ladder(Side side) const { return ladders_[static_cast<std::size_t>(side)]; }

    Order toOrder(const Node& node) const;
    static LevelView toView(const Level& level) {
        return {level.price, level.quantity, level.order_count};
    }
    std::optional<LevelView> bestLevel(Side side) const;

    BookStatus reduceOrder(OrderId id, Quantity quantity);
    void insertOrder(const Order& order, std::size_t slot);
    void removeOrder(std::size_t slot);

    std::size_t findSlot(OrderId id) const;
    void eraseSlot(std::size_t hole);
    void resize(std::size_t capacity);

    static std::size_t findRung(const Ladder& ladder, Price rank);
    Index findOrCreateLevel(Side side, Price price);
    void removeLevel(Index index);

    std::vector<Slot> slots_;  // power of two, at most half full
    std::vector<Node> nodes_;
    std::vector<Level> levels_;
    Ladder ladders_[2];
    std::size_t order_count_{};
    unsigned hash_shift_{};
    Index free_node_{kNil};
    Index free_level_{kNil};
};

static_assert(OrderBookLike<FastOrderBook>);

}  // namespace orderflow
