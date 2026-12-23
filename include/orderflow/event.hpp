#pragma once

#include "orderflow/order.hpp"

namespace orderflow {

enum class EventType : std::uint8_t { Add, Cancel, Delete, Execute, Replace };

// One book-mutating market data event, independent of the wire format.
//
//   Add      id, side, price, quantity
//   Cancel   id, quantity (shares removed, not shares remaining)
//   Delete   id
//   Execute  id, quantity; price is the reported execution price when the feed
//            gives one (ITCH 'C'), otherwise 0. It never affects the book.
//   Replace  id (old), new_id, price, quantity; the side is inherited
//
// Unused fields are zero.
struct Event {
    Timestamp timestamp{};
    OrderId id{};
    OrderId new_id{};
    Price price{};
    Quantity quantity{};
    InstrumentId instrument{};
    EventType type{};
    Side side{};

    friend bool operator==(const Event&, const Event&) = default;
};

static_assert(sizeof(Event) == 40);

}  // namespace orderflow
