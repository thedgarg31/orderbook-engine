// Differential test: drive the real OrderBook and a deliberately simple
// reference book (std::map + std::list, no performance tricks) with the same
// random order flow, and require identical trades and identical final depth.
// The real book's validate() is also checked along the way.

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <list>
#include <map>
#include <random>
#include <unordered_map>
#include <vector>

#include "ob/order_book.hpp"
#include "recording_listener.hpp"

namespace {

using namespace ob;

struct RefOrder {
    OrderId id;
    Quantity remaining;
};

// Straightforward price-time priority book. Easy to convince yourself it is right.
class ReferenceBook {
public:
    std::vector<Trade> trades;

    void addLimit(OrderId id, Side side, Price price, Quantity qty, TimeInForce tif) {
        if (tif == TimeInForce::FOK && available(side, price) < qty) return;
        qty = match(id, side, price, qty);
        if (qty > 0 && tif == TimeInForce::GTC) rest(id, side, price, qty);
    }

    void addMarket(OrderId id, Side side, Quantity qty) {
        match(id, side, side == Side::Buy ? kMax : kMin, qty);
    }

    bool cancel(OrderId id) {
        auto it = index_.find(id);
        if (it == index_.end()) return false;
        auto [side, price] = it->second;
        auto removeFrom = [&](auto& levels) {
            auto& queue = levels[price];
            queue.remove_if([&](const RefOrder& o) { return o.id == id; });
            if (queue.empty()) levels.erase(price);
        };
        side == Side::Buy ? removeFrom(bids_) : removeFrom(asks_);
        index_.erase(it);
        return true;
    }

    bool modify(OrderId id, Price price, Quantity qty) {
        auto it = index_.find(id);
        if (it == index_.end()) return false;
        if (qty == 0) return cancel(id);
        auto [side, oldPrice] = it->second;
        RefOrder* order = find(side, oldPrice, id);
        if (price == oldPrice && qty <= order->remaining) {
            order->remaining = qty;
            return true;
        }
        cancel(id);
        addLimit(id, side, price, qty, TimeInForce::GTC);
        return true;
    }

    std::vector<LevelInfo> depth(Side side) const {
        std::vector<LevelInfo> out;
        auto collect = [&](const auto& levels) {
            for (const auto& [price, queue] : levels) {
                std::uint64_t total = 0;
                for (const auto& o : queue) total += o.remaining;
                out.push_back({price, total, static_cast<std::uint32_t>(queue.size())});
            }
        };
        side == Side::Buy ? collect(bids_) : collect(asks_);
        return out;
    }

    static constexpr Price kMin = 1;
    static constexpr Price kMax = 2'000;

private:
    Quantity match(OrderId id, Side side, Price limit, Quantity qty) {
        auto sweep = [&](auto& levels, auto crosses) {
            while (qty > 0 && !levels.empty() && crosses(levels.begin()->first)) {
                auto level = levels.begin();
                auto& queue = level->second;
                RefOrder& resting = queue.front();
                const Quantity fill = std::min(qty, resting.remaining);
                trades.push_back({id, resting.id, level->first, fill, side});
                qty -= fill;
                resting.remaining -= fill;
                if (resting.remaining == 0) {
                    index_.erase(resting.id);
                    queue.pop_front();
                    if (queue.empty()) levels.erase(level);
                }
            }
        };
        if (side == Side::Buy) {
            sweep(asks_, [&](Price p) { return p <= limit; });
        } else {
            sweep(bids_, [&](Price p) { return p >= limit; });
        }
        return qty;
    }

    std::uint64_t available(Side side, Price limit) const {
        std::uint64_t total = 0;
        auto sum = [&](const auto& levels, auto ok) {
            for (const auto& [price, queue] : levels) {
                if (!ok(price)) break;
                for (const auto& o : queue) total += o.remaining;
            }
        };
        if (side == Side::Buy) {
            sum(asks_, [&](Price p) { return p <= limit; });
        } else {
            sum(bids_, [&](Price p) { return p >= limit; });
        }
        return total;
    }

    void rest(OrderId id, Side side, Price price, Quantity qty) {
        if (side == Side::Buy) {
            bids_[price].push_back({id, qty});
        } else {
            asks_[price].push_back({id, qty});
        }
        index_[id] = {side, price};
    }

    RefOrder* find(Side side, Price price, OrderId id) {
        auto& queue = side == Side::Buy ? bids_[price] : asks_[price];
        for (auto& o : queue) {
            if (o.id == id) return &o;
        }
        return nullptr;
    }

    std::map<Price, std::list<RefOrder>, std::greater<>> bids_;  // best (highest) first
    std::map<Price, std::list<RefOrder>> asks_;                  // best (lowest) first
    std::unordered_map<OrderId, std::pair<Side, Price>> index_;
};

bool sameTrades(const std::vector<Trade>& a, const std::vector<Trade>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const Trade& x, const Trade& y) {
        return x.aggressorId == y.aggressorId && x.restingId == y.restingId &&
               x.price == y.price && x.quantity == y.quantity &&
               x.aggressorSide == y.aggressorSide;
    });
}

class RandomizedTest : public ::testing::TestWithParam<std::uint64_t> {};

TEST_P(RandomizedTest, MatchesReferenceBook) {
    ob::testing::RecordingListener events;
    OrderBook book({.minPrice = ReferenceBook::kMin, .maxPrice = ReferenceBook::kMax, .maxOrders = 20'000},
                   events);
    ReferenceBook reference;

    std::mt19937_64 rng(GetParam());
    auto uniform = [&](std::int64_t lo, std::int64_t hi) {
        return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng);
    };

    std::vector<OrderId> ids;  // ids we have used, so cancels/modifies hit real orders
    OrderId nextId = 1;
    constexpr Price kMid = 1'000;

    for (int step = 0; step < 20'000; ++step) {
        const auto roll = uniform(0, 99);
        const Side side = uniform(0, 1) == 0 ? Side::Buy : Side::Sell;
        // Prices cluster around the mid; buys skew low and sells skew high, with
        // enough overlap that a good share of orders cross.
        const Price price = side == Side::Buy ? kMid - uniform(-5, 20) : kMid + uniform(-5, 20);
        const auto qty = static_cast<Quantity>(uniform(1, 50));

        if (roll < 55) {
            const auto tifRoll = uniform(0, 9);
            const TimeInForce tif = tifRoll < 8 ? TimeInForce::GTC
                                  : tifRoll == 8 ? TimeInForce::IOC
                                                 : TimeInForce::FOK;
            book.addLimit(nextId, side, price, qty, tif);
            reference.addLimit(nextId, side, price, qty, tif);
            ids.push_back(nextId++);
        } else if (roll < 65) {
            book.addMarket(nextId, side, qty);
            reference.addMarket(nextId, side, qty);
            ++nextId;
        } else if (roll < 90 && !ids.empty()) {
            const OrderId id = ids[static_cast<std::size_t>(uniform(0, static_cast<std::int64_t>(ids.size()) - 1))];
            ASSERT_EQ(book.cancel(id), reference.cancel(id)) << "step " << step;
        } else if (!ids.empty()) {
            const OrderId id = ids[static_cast<std::size_t>(uniform(0, static_cast<std::int64_t>(ids.size()) - 1))];
            const Price newPrice = std::clamp<Price>(price, ReferenceBook::kMin, ReferenceBook::kMax);
            const auto newQty = static_cast<Quantity>(uniform(0, 50));
            ASSERT_EQ(book.modify(id, newPrice, newQty), reference.modify(id, newPrice, newQty))
                << "step " << step;
        }

        ASSERT_EQ(events.trades.size(), reference.trades.size()) << "step " << step;
        if (step % 1'000 == 0) {
            ASSERT_EQ(book.validate(), "") << "step " << step;
        }
    }

    EXPECT_TRUE(sameTrades(events.trades, reference.trades));
    EXPECT_EQ(book.depth(Side::Buy, 100'000), reference.depth(Side::Buy));
    EXPECT_EQ(book.depth(Side::Sell, 100'000), reference.depth(Side::Sell));
    EXPECT_EQ(book.validate(), "");
    EXPECT_GT(events.trades.size(), 1'000u);  // make sure the flow actually exercised matching
}

INSTANTIATE_TEST_SUITE_P(Seeds, RandomizedTest, ::testing::Values(1u, 7u, 42u, 2024u, 99991u));

}  // namespace
