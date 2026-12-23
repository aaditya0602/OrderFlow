#include "orderflow/order_book.hpp"

#include <algorithm>
#include <iterator>

namespace orderflow {
namespace {

template <class Levels>
std::optional<LevelView> bestLevel(const Levels& levels) {
    if (levels.empty()) return std::nullopt;
    const auto& [price, level] = *levels.begin();
    return LevelView{price, level.quantity, static_cast<std::uint32_t>(level.orders.size())};
}

}  // namespace

BookStatus OrderBook::addOrder(const Order& order) {
    if (order.quantity == 0) return BookStatus::InvalidQuantity;
    if (order.price <= 0) return BookStatus::InvalidPrice;
    const auto [entry, inserted] = index_.try_emplace(order.id);
    if (!inserted) return BookStatus::DuplicateOrderId;

    Level& level = order.side == Side::Buy ? bids_[order.price] : asks_[order.price];
    level.orders.push_back(order);
    level.quantity += order.quantity;
    entry->second = std::prev(level.orders.end());
    return BookStatus::Ok;
}

BookStatus OrderBook::reduceOrder(OrderId id, Quantity quantity) {
    const auto entry = index_.find(id);
    if (entry == index_.end()) return BookStatus::UnknownOrderId;
    if (quantity == 0 || quantity > entry->second->quantity) return BookStatus::InvalidQuantity;
    reduceEntry(entry, quantity);
    return BookStatus::Ok;
}

void OrderBook::reduceEntry(Index::iterator entry, Quantity quantity) {
    const auto node = entry->second;
    const auto reduce = [&](auto& levels) {
        const auto level = levels.find(node->price);
        level->second.quantity -= quantity;
        node->quantity -= quantity;
        if (node->quantity != 0) return;
        level->second.orders.erase(node);
        index_.erase(entry);
        if (level->second.orders.empty()) levels.erase(level);
    };
    node->side == Side::Buy ? reduce(bids_) : reduce(asks_);
}

BookStatus OrderBook::cancelOrder(OrderId id, Quantity quantity) {
    return reduceOrder(id, quantity);
}

BookStatus OrderBook::executeOrder(OrderId id, Quantity quantity) {
    return reduceOrder(id, quantity);
}

BookStatus OrderBook::deleteOrder(OrderId id) {
    const auto entry = index_.find(id);
    if (entry == index_.end()) return BookStatus::UnknownOrderId;
    reduceEntry(entry, entry->second->quantity);
    return BookStatus::Ok;
}

BookStatus OrderBook::replaceOrder(OrderId id, OrderId new_id, Price price, Quantity quantity,
                                   Timestamp timestamp) {
    const auto entry = index_.find(id);
    if (entry == index_.end()) return BookStatus::UnknownOrderId;
    if (quantity == 0) return BookStatus::InvalidQuantity;
    if (price <= 0) return BookStatus::InvalidPrice;
    if (new_id != id && index_.contains(new_id)) return BookStatus::DuplicateOrderId;

    const Side side = entry->second->side;
    reduceEntry(entry, entry->second->quantity);
    return addOrder(Order{new_id, timestamp, price, quantity, side});
}

std::optional<LevelView> OrderBook::getBestBid() const { return bestLevel(bids_); }

std::optional<LevelView> OrderBook::getBestAsk() const { return bestLevel(asks_); }

std::optional<Price> OrderBook::getSpread() const {
    if (bids_.empty() || asks_.empty()) return std::nullopt;
    return asks_.begin()->first - bids_.begin()->first;
}

std::vector<LevelView> OrderBook::getMarketDepth(Side side, std::size_t max_levels) const {
    std::vector<LevelView> depth;
    depth.reserve(std::min(max_levels, levelCount(side)));
    const auto collect = [&](const auto& levels) {
        for (const auto& [price, level] : levels) {
            if (depth.size() == max_levels) break;
            depth.push_back(
                {price, level.quantity, static_cast<std::uint32_t>(level.orders.size())});
        }
    };
    side == Side::Buy ? collect(bids_) : collect(asks_);
    return depth;
}

std::optional<Order> OrderBook::findOrder(OrderId id) const {
    const auto entry = index_.find(id);
    if (entry == index_.end()) return std::nullopt;
    return *entry->second;
}

std::optional<Order> OrderBook::bestOrder(Side side) const {
    const auto front = [](const auto& levels) -> std::optional<Order> {
        if (levels.empty()) return std::nullopt;
        return levels.begin()->second.orders.front();
    };
    return side == Side::Buy ? front(bids_) : front(asks_);
}

bool OrderBook::checkInvariants() const {
    std::size_t orders = 0;
    const auto check = [&](const auto& levels, Side side) {
        for (const auto& [price, level] : levels) {
            if (price <= 0 || level.orders.empty()) return false;
            std::uint64_t total = 0;
            for (const Order& order : level.orders) {
                if (order.quantity == 0 || order.price != price || order.side != side) return false;
                const auto entry = index_.find(order.id);
                if (entry == index_.end() || &*entry->second != &order) return false;
                total += order.quantity;
                ++orders;
            }
            if (total != level.quantity) return false;
        }
        return true;
    };
    return check(bids_, Side::Buy) && check(asks_, Side::Sell) && orders == index_.size();
}

}  // namespace orderflow
