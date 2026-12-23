#pragma once

#include <cstdint>

namespace orderflow {

using OrderId = std::uint64_t;
using Timestamp = std::uint64_t;  // nanoseconds since midnight, as in ITCH
using Price = std::int64_t;       // fixed point, 1/10000 of a dollar
using Quantity = std::uint32_t;
using InstrumentId = std::uint16_t;  // ITCH stock locate code

inline constexpr Price kPriceScale = 10'000;

enum class Side : std::uint8_t { Buy, Sell };

constexpr Side opposite(Side side) { return side == Side::Buy ? Side::Sell : Side::Buy; }

struct Order {
    OrderId id{};
    Timestamp timestamp{};
    Price price{};
    Quantity quantity{};
    Side side{};

    friend bool operator==(const Order&, const Order&) = default;
};

}  // namespace orderflow
