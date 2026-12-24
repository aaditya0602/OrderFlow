#include "orderflow/fast_order_book.hpp"

#include <algorithm>
#include <bit>
#include <stdexcept>

namespace orderflow {

FastOrderBook::FastOrderBook(std::size_t expected_orders) {
    constexpr std::size_t kMinOrders = 16;
    constexpr std::size_t kMaxReservedLevels = 4096;
    resize(std::bit_ceil(std::max(expected_orders, kMinOrders)));
    const std::size_t levels = std::min(nodes_.size(), kMaxReservedLevels);
    levels_.reserve(levels);
    for (Ladder& rungs : ladders_) rungs.reserve(levels);
}

BookStatus FastOrderBook::addOrder(const Order& order) {
    if (order.quantity == 0) return BookStatus::InvalidQuantity;
    if (order.price <= 0) return BookStatus::InvalidPrice;
    std::size_t slot = findSlot(order.id);
    if (slots_[slot].node != kNil) return BookStatus::DuplicateOrderId;
    if (free_node_ == kNil) {
        resize(nodes_.size() * 2);
        slot = findSlot(order.id);
    }
    insertOrder(order, slot);
    return BookStatus::Ok;
}

BookStatus FastOrderBook::deleteOrder(OrderId id) {
    const std::size_t slot = findSlot(id);
    if (slots_[slot].node == kNil) return BookStatus::UnknownOrderId;
    removeOrder(slot);
    return BookStatus::Ok;
}

BookStatus FastOrderBook::reduceOrder(OrderId id, Quantity quantity) {
    const std::size_t slot = findSlot(id);
    if (slots_[slot].node == kNil) return BookStatus::UnknownOrderId;
    Node& node = nodes_[slots_[slot].node];
    if (quantity == 0 || quantity > node.quantity) return BookStatus::InvalidQuantity;
    if (quantity == node.quantity) {
        removeOrder(slot);
    } else {
        node.quantity -= quantity;
        levels_[node.level].quantity -= quantity;
    }
    return BookStatus::Ok;
}

BookStatus FastOrderBook::replaceOrder(OrderId id, OrderId new_id, Price price, Quantity quantity,
                                       Timestamp timestamp) {
    const std::size_t slot = findSlot(id);
    if (slots_[slot].node == kNil) return BookStatus::UnknownOrderId;
    if (quantity == 0) return BookStatus::InvalidQuantity;
    if (price <= 0) return BookStatus::InvalidPrice;
    if (new_id != id && slots_[findSlot(new_id)].node != kNil) return BookStatus::DuplicateOrderId;

    const Side side = levels_[nodes_[slots_[slot].node].level].side;
    removeOrder(slot);
    insertOrder(Order{new_id, timestamp, price, quantity, side}, findSlot(new_id));
    return BookStatus::Ok;
}

std::optional<Price> FastOrderBook::getSpread() const {
    const auto bid = getBestBid();
    const auto ask = getBestAsk();
    if (!bid || !ask) return std::nullopt;
    return ask->price - bid->price;
}

std::vector<LevelView> FastOrderBook::getMarketDepth(Side side, std::size_t max_levels) const {
    const Ladder& rungs = ladder(side);
    std::vector<LevelView> depth(std::min(max_levels, rungs.size()));
    std::transform(rungs.rbegin(), rungs.rbegin() + static_cast<std::ptrdiff_t>(depth.size()),
                   depth.begin(), [this](const Rung& rung) { return toView(levels_[rung.level]); });
    return depth;
}

std::optional<Order> FastOrderBook::findOrder(OrderId id) const {
    const Index node = slots_[findSlot(id)].node;
    if (node == kNil) return std::nullopt;
    return toOrder(nodes_[node]);
}

std::optional<Order> FastOrderBook::bestOrder(Side side) const {
    if (ladder(side).empty()) return std::nullopt;
    return toOrder(nodes_[levels_[ladder(side).back().level].head]);
}

std::optional<LevelView> FastOrderBook::bestLevel(Side side) const {
    if (ladder(side).empty()) return std::nullopt;
    return toView(levels_[ladder(side).back().level]);
}

Order FastOrderBook::toOrder(const Node& node) const {
    const Level& level = levels_[node.level];
    return {node.id, node.timestamp, level.price, node.quantity, level.side};
}

// `slot` must be the empty slot findSlot returned for this id, and a node must be free.
void FastOrderBook::insertOrder(const Order& order, std::size_t slot) {
    const Index index = free_node_;
    free_node_ = nodes_[index].next;
    slots_[slot] = {hashId(order.id), index};
    ++order_count_;

    const Index level_index = findOrCreateLevel(order.side, order.price);
    Level& level = levels_[level_index];
    nodes_[index] = {order.id, order.timestamp, order.quantity, level_index, level.tail, kNil};
    (level.tail == kNil ? level.head : nodes_[level.tail].next) = index;
    level.tail = index;
    level.quantity += order.quantity;
    ++level.order_count;
}

void FastOrderBook::removeOrder(std::size_t slot) {
    const Index index = slots_[slot].node;
    eraseSlot(slot);
    --order_count_;

    Node& node = nodes_[index];
    Level& level = levels_[node.level];
    (node.prev == kNil ? level.head : nodes_[node.prev].next) = node.next;
    (node.next == kNil ? level.tail : nodes_[node.next].prev) = node.prev;
    level.quantity -= node.quantity;
    if (--level.order_count == 0) removeLevel(node.level);

    node.next = free_node_;
    free_node_ = index;
}

// The slot holding `id`, or the empty slot where it would be inserted.
std::size_t FastOrderBook::findSlot(OrderId id) const {
    const std::uint32_t hash = hashId(id);
    const std::size_t mask = slots_.size() - 1;
    std::size_t slot = hash >> hash_shift_;
    while (slots_[slot].node != kNil &&
           (slots_[slot].hash != hash || nodes_[slots_[slot].node].id != id))
        slot = (slot + 1) & mask;
    return slot;
}

void FastOrderBook::prefetch(const Event& e, int stage, std::uint32_t& hint) const {
    const auto load = [](const auto& pool, std::size_t index) {
        if (index < pool.size()) __builtin_prefetch(pool.data() + index);
    };
    if (stage == 0) {
        load(slots_, hashId(e.id) >> hash_shift_);
        if (e.type == EventType::Replace) load(slots_, hashId(e.new_id) >> hash_shift_);
        hint = kNil;
    } else if (e.type == EventType::Add) {
        const Ladder& rungs = ladder(e.side);
        if (stage == 1) {
            load(nodes_, free_node_);
            load(rungs, rungs.size() - 1);
        } else if (stage == 2) {
            const std::size_t position = findRung(rungs, rankOf(e.side, e.price));
            if (position < rungs.size()) hint = rungs[position].level;
            load(levels_, hint);
        } else if (hint < levels_.size()) {
            load(nodes_, levels_[hint].tail);
        }
    } else if (stage == 1) {
        // Only the hash is compared, as the id would have to be read from the node.
        const std::uint32_t hash = hashId(e.id);
        std::size_t slot = hash >> hash_shift_;
        while (slots_[slot].node != kNil && slots_[slot].hash != hash)
            slot = (slot + 1) & (slots_.size() - 1);
        hint = slots_[slot].node;
        load(nodes_, hint);
    } else if (stage == 2 && hint < nodes_.size()) {
        load(levels_, nodes_[hint].level);
        load(nodes_, nodes_[hint].prev);
        load(nodes_, nodes_[hint].next);
    }
}

// Closes the gap instead of leaving a tombstone, so probe lengths do not degrade
// over a long session.
void FastOrderBook::eraseSlot(std::size_t hole) {
    const std::size_t mask = slots_.size() - 1;
    for (std::size_t slot = (hole + 1) & mask; slots_[slot].node != kNil;
         slot = (slot + 1) & mask) {
        // An entry may move back into the hole unless that is before its home slot.
        const std::size_t home = slots_[slot].hash >> hash_shift_;
        if (((slot - home) & mask) >= ((slot - hole) & mask)) {
            slots_[hole] = slots_[slot];
            hole = slot;
        }
    }
    slots_[hole].node = kNil;
}

// Grows the pool to `capacity` (a power of two) and rebuilds the index at twice that size.
void FastOrderBook::resize(std::size_t capacity) {
    if (capacity > std::size_t{1} << 31) throw std::length_error("FastOrderBook: too many orders");
    std::vector<Slot> slots(capacity * 2);
    const std::size_t old_capacity = nodes_.size();
    nodes_.resize(capacity);
    for (std::size_t i = capacity; i-- > old_capacity;) {
        nodes_[i].next = free_node_;
        free_node_ = static_cast<Index>(i);
    }

    hash_shift_ = 32U - static_cast<unsigned>(std::countr_zero(slots.size()));
    for (const Slot& entry : slots_) {
        if (entry.node == kNil) continue;
        std::size_t slot = entry.hash >> hash_shift_;
        while (slots[slot].node != kNil) slot = (slot + 1) & (slots.size() - 1);
        slots[slot] = entry;
    }
    slots_ = std::move(slots);
}

// Position of the first rung with at least this rank. Searches from the touch in
// doubling steps, because that is where most orders arrive.
std::size_t FastOrderBook::findRung(const Ladder& ladder, Price rank) {
    std::size_t end = ladder.size();  // rungs from here on have at least this rank
    std::size_t step = 1;
    while (step <= end && ladder[end - step].rank >= rank) {
        end -= step;
        step *= 2;
    }
    const std::size_t begin = step <= end ? end - step + 1 : 0;
    const auto it = std::lower_bound(ladder.begin() + static_cast<std::ptrdiff_t>(begin),
                                     ladder.begin() + static_cast<std::ptrdiff_t>(end), rank,
                                     [](const Rung& rung, Price r) { return rung.rank < r; });
    return static_cast<std::size_t>(it - ladder.begin());
}

FastOrderBook::Index FastOrderBook::findOrCreateLevel(Side side, Price price) {
    Ladder& rungs = ladder(side);
    const Price rank = rankOf(side, price);
    const std::size_t position = findRung(rungs, rank);
    if (position < rungs.size() && rungs[position].rank == rank) return rungs[position].level;

    Index index = free_level_;
    if (index == kNil) {
        index = static_cast<Index>(levels_.size());
        levels_.emplace_back();
    } else {
        free_level_ = levels_[index].head;
    }
    levels_[index] = {price, 0, 0, kNil, kNil, side};
    rungs.insert(rungs.begin() + static_cast<std::ptrdiff_t>(position), {rank, index});
    return index;
}

void FastOrderBook::removeLevel(Index index) {
    Level& level = levels_[index];
    Ladder& rungs = ladder(level.side);
    const std::size_t position = findRung(rungs, rankOf(level.side, level.price));
    rungs.erase(rungs.begin() + static_cast<std::ptrdiff_t>(position));
    level.head = free_level_;
    free_level_ = index;
}

bool FastOrderBook::checkInvariants() const {
    std::size_t orders = 0;
    for (const Side side : {Side::Buy, Side::Sell}) {
        const Ladder& rungs = ladder(side);
        for (std::size_t i = 0; i < rungs.size(); ++i) {
            const Level& level = levels_[rungs[i].level];
            if (i > 0 && rungs[i - 1].rank >= rungs[i].rank) return false;
            if (level.side != side || level.price <= 0) return false;
            if (rungs[i].rank != rankOf(side, level.price)) return false;

            std::uint64_t quantity = 0;
            std::uint32_t count = 0;
            Index prev = kNil;
            for (Index n = level.head; n != kNil; prev = n, n = nodes_[n].next) {
                const Node& node = nodes_[n];
                if (node.quantity == 0 || node.prev != prev) return false;
                if (node.level != rungs[i].level || slots_[findSlot(node.id)].node != n)
                    return false;
                quantity += node.quantity;
                if (++count > order_count_) return false;  // also stops on a cycle
            }
            if (count == 0 || level.tail != prev) return false;
            if (count != level.order_count || quantity != level.quantity) return false;
            orders += count;
        }
    }

    // Every node and level is either in use or on its free list.
    std::size_t free_nodes = 0;
    for (Index n = free_node_; n != kNil && free_nodes <= nodes_.size(); n = nodes_[n].next)
        ++free_nodes;
    std::size_t free_levels = 0;
    for (Index l = free_level_; l != kNil && free_levels <= levels_.size(); l = levels_[l].head)
        ++free_levels;
    const auto used_slots = std::count_if(slots_.begin(), slots_.end(),
                                          [](const Slot& slot) { return slot.node != kNil; });
    return orders == order_count_ && static_cast<std::size_t>(used_slots) == order_count_ &&
           free_nodes + order_count_ == nodes_.size() &&
           free_levels + ladders_[0].size() + ladders_[1].size() == levels_.size();
}

}  // namespace orderflow
