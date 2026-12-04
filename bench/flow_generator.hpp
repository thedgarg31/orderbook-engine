#pragma once

// Synthetic order flow shared by the Google Benchmark binary and the latency
// harness. Operations are generated up front so random number generation is
// never part of what gets timed.

#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "ob/order_book.hpp"

namespace ob::bench {

enum class OpType : std::uint8_t { Limit, Market, Cancel, Modify };

struct Op {
    OpType type;
    Side side;
    OrderId id;
    Price price;
    Quantity quantity;
};

struct FlowConfig {
    std::size_t count = 1'000'000;
    std::uint64_t seed = 42;
    Price mid = 50'000;
    // Percentages; the remainder after these three is modify.
    int limitPct = 55;
    int marketPct = 5;
    int cancelPct = 35;
};

// Book used by both benchmark binaries: 100k ticks of price range, 1M order slots.
inline constexpr BookConfig kBenchBook{.minPrice = 1, .maxPrice = 100'000, .maxOrders = 1 << 20};

// Roughly what a busy single-instrument feed looks like: mostly passive limit
// orders a few ticks from the touch, lots of cancels, a few aggressive orders.
inline std::vector<Op> generateFlow(const FlowConfig& cfg) {
    std::mt19937_64 rng(cfg.seed);
    auto uniform = [&](std::int64_t lo, std::int64_t hi) {
        return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng);
    };

    struct Live {
        OrderId id;
        Side side;
    };
    std::vector<Live> live;  // ids that may still be resting
    live.reserve(cfg.count);

    std::vector<Op> ops;
    ops.reserve(cfg.count);
    OrderId nextId = 1;

    // A passive-ish price: up to 30 ticks behind the mid, occasionally a few
    // ticks through it so some limit orders cross and trade.
    auto priceFor = [&](Side side) {
        const Price offset = uniform(-3, 30);
        return side == Side::Buy ? cfg.mid - offset : cfg.mid + offset;
    };

    while (ops.size() < cfg.count) {
        const auto roll = uniform(0, 99);
        const Side side = uniform(0, 1) == 0 ? Side::Buy : Side::Sell;

        if (roll < cfg.limitPct || live.empty()) {
            const OrderId id = nextId++;
            ops.push_back({OpType::Limit, side, id, priceFor(side), static_cast<Quantity>(uniform(1, 100))});
            live.push_back({id, side});
        } else if (roll < cfg.limitPct + cfg.marketPct) {
            ops.push_back({OpType::Market, side, nextId++, 0, static_cast<Quantity>(uniform(1, 200))});
        } else if (roll < cfg.limitPct + cfg.marketPct + cfg.cancelPct) {
            // Cancel a random earlier order (it may already have been filled,
            // which is realistic: cancels race with fills on real venues).
            const auto pick = static_cast<std::size_t>(uniform(0, static_cast<std::int64_t>(live.size()) - 1));
            ops.push_back({OpType::Cancel, live[pick].side, live[pick].id, 0, 0});
            live[pick] = live.back();
            live.pop_back();
        } else {
            const auto pick = static_cast<std::size_t>(uniform(0, static_cast<std::int64_t>(live.size()) - 1));
            const Side s = live[pick].side;
            ops.push_back({OpType::Modify, s, live[pick].id, priceFor(s), static_cast<Quantity>(uniform(1, 100))});
        }
    }
    return ops;
}

inline void apply(OrderBook& book, const Op& op) {
    switch (op.type) {
        case OpType::Limit: book.addLimit(op.id, op.side, op.price, op.quantity); break;
        case OpType::Market: book.addMarket(op.id, op.side, op.quantity); break;
        case OpType::Cancel: book.cancel(op.id); break;
        case OpType::Modify: book.modify(op.id, op.price, op.quantity); break;
    }
}

}  // namespace ob::bench
