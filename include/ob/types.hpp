#pragma once

#include <cstdint>

namespace ob {

// Prices are integer ticks, never floating point: tick arithmetic is exact and
// a price maps directly to an array index in the book.
using OrderId = std::uint64_t;
using Price = std::int64_t;
using Quantity = std::uint32_t;

enum class Side : std::uint8_t { Buy, Sell };

// GTC: rest whatever does not fill immediately.
// IOC: fill what you can right now, cancel the rest.
// FOK: fill the whole quantity right now, or do nothing at all.
enum class TimeInForce : std::uint8_t { GTC, IOC, FOK };

enum class RejectReason : std::uint8_t {
    InvalidOrderId,    // id 0 is reserved as the "empty" key of the id map
    DuplicateOrderId,  // an order with this id is already resting
    InvalidQuantity,   // quantity must be > 0
    PriceOutOfRange,   // price outside the book's configured [minPrice, maxPrice]
    PoolExhausted,     // no free order slots left to rest a new order
    UnknownOrder,      // cancel/modify of an id that is not resting
};

constexpr Side opposite(Side side) noexcept {
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

constexpr const char* toString(Side side) noexcept {
    return side == Side::Buy ? "BUY" : "SELL";
}

constexpr const char* toString(RejectReason reason) noexcept {
    switch (reason) {
        case RejectReason::InvalidOrderId: return "InvalidOrderId";
        case RejectReason::DuplicateOrderId: return "DuplicateOrderId";
        case RejectReason::InvalidQuantity: return "InvalidQuantity";
        case RejectReason::PriceOutOfRange: return "PriceOutOfRange";
        case RejectReason::PoolExhausted: return "PoolExhausted";
        case RejectReason::UnknownOrder: return "UnknownOrder";
    }
    return "Unknown";
}

}  // namespace ob
