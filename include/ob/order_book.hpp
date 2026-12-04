#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ob/events.hpp"
#include "ob/object_pool.hpp"
#include "ob/order_id_map.hpp"
#include "ob/types.hpp"

namespace ob {

struct BookConfig {
    Price minPrice = 1;              // lowest tradable price, in ticks
    Price maxPrice = 100'000;        // highest tradable price, in ticks
    std::size_t maxOrders = 1 << 20; // max resting orders (sizes the pool and id map)
};

// A resting order. It is also a node of its price level's doubly-linked FIFO
// queue ("intrusive" list: the links live inside the order itself, so linking
// and unlinking never allocate).
struct Order {
    OrderId id = 0;
    Price price = 0;
    Quantity remaining = 0;
    Side side = Side::Buy;
    Order* prev = nullptr;
    Order* next = nullptr;
};

// All resting orders at one price, oldest first (time priority).
struct PriceLevel {
    Order* head = nullptr;  // oldest order: matched first
    Order* tail = nullptr;  // newest order: new arrivals go here
    std::uint64_t totalQuantity = 0;
    std::uint32_t orderCount = 0;

    [[nodiscard]] bool empty() const noexcept { return head == nullptr; }
};

// Aggregated view of one price level, for depth snapshots.
struct LevelInfo {
    Price price;
    std::uint64_t quantity;
    std::uint32_t orderCount;

    bool operator==(const LevelInfo&) const = default;
};

// Single-instrument limit order book with price-time priority matching.
//
// Layout: each side is a flat array of PriceLevel indexed by (price - minPrice).
// Finding the level for a price is one subtraction, and neighbouring prices
// are neighbours in memory. The cost is memory proportional to the price
// range, and a linear scan to find the next best price when the best level
// empties (usually a few ticks, because books are dense near the top).
//
// Not thread-safe: one thread owns the book, as in most matching engines.
class OrderBook {
public:
    OrderBook(const BookConfig& config, EventListener& listener);

    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    // Each call returns true if the order was accepted (or the cancel/modify
    // applied) and false if it was rejected; the reason goes to onRejected.
    bool addLimit(OrderId id, Side side, Price price, Quantity quantity,
                  TimeInForce tif = TimeInForce::GTC);
    bool addMarket(OrderId id, Side side, Quantity quantity);
    bool cancel(OrderId id);

    // Change a resting order's price and/or quantity.
    // Same price and a smaller quantity keeps time priority (reduced in place).
    // Anything else is cancel-replace: the order goes to the back of the queue
    // at its new price, and may trade immediately if the new price crosses.
    // A new quantity of 0 cancels the order.
    bool modify(OrderId id, Price newPrice, Quantity newQuantity);

    [[nodiscard]] std::optional<Price> bestBid() const noexcept;
    [[nodiscard]] std::optional<Price> bestAsk() const noexcept;
    [[nodiscard]] std::uint64_t volumeAt(Side side, Price price) const noexcept;
    [[nodiscard]] std::size_t orderCount() const noexcept { return orders_.size(); }
    [[nodiscard]] bool contains(OrderId id) const noexcept { return orders_.find(id) != nullptr; }

    // Up to maxLevels non-empty levels, best price first. Allocates: meant for
    // tools and tests, not the hot path.
    [[nodiscard]] std::vector<LevelInfo> depth(Side side, std::size_t maxLevels) const;

    // Walks the whole book and checks every internal invariant (links, cached
    // totals, best prices, id map, pool accounting, book not crossed).
    // Returns an empty string if everything holds, otherwise what is broken.
    // O(price range + orders): for tests and debugging only.
    [[nodiscard]] std::string validate() const;

private:
    // Accept checks shared by limit and market orders.
    bool checkNewOrder(OrderId id, Quantity quantity);

    // Trades `quantity` against the opposite side, best price first, as long as
    // the best opposite price is no worse than `limit`. Returns what is left.
    Quantity match(OrderId id, Side side, Price limit, Quantity quantity);

    // True if the opposite side holds at least `quantity` at prices no worse
    // than `limit` (used by FOK before any trading happens).
    [[nodiscard]] bool canFill(Side side, Price limit, Quantity quantity) const noexcept;

    void rest(OrderId id, Side side, Price price, Quantity quantity);
    void remove(Order* order);

    // Does an aggressor on `side` with limit price `limit` cross the book?
    [[nodiscard]] bool crosses(Side side, Price limit) const noexcept {
        return side == Side::Buy ? bestAsk_ <= limit : bestBid_ >= limit;
    }

    [[nodiscard]] bool inRange(Price price) const noexcept {
        return price >= minPrice_ && price <= maxPrice_;
    }

    [[nodiscard]] PriceLevel& levelAt(Side side, Price price) noexcept;
    [[nodiscard]] const PriceLevel& levelAt(Side side, Price price) const noexcept;

    // Move bestBid_/bestAsk_ to the next non-empty level after the best one emptied.
    void refreshBestBid() noexcept;
    void refreshBestAsk() noexcept;

    Price minPrice_;
    Price maxPrice_;

    // Sentinels for "side is empty", chosen so crosses() needs no special case:
    // an empty ask side has bestAsk_ above every valid price, and vice versa.
    Price noBid_;
    Price noAsk_;
    Price bestBid_;
    Price bestAsk_;

    std::size_t bidOrderCount_ = 0;
    std::size_t askOrderCount_ = 0;

    std::vector<PriceLevel> bids_;
    std::vector<PriceLevel> asks_;
    ObjectPool<Order> pool_;
    OrderIdMap<Order*> orders_;
    EventListener& listener_;
};

}  // namespace ob
