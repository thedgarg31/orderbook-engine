#include "ob/order_book.hpp"

#include <algorithm>
#include <stdexcept>

namespace ob {

OrderBook::OrderBook(const BookConfig& config, EventListener& listener)
    : minPrice_(config.minPrice),
      maxPrice_(config.maxPrice),
      noBid_(config.minPrice - 1),
      noAsk_(config.maxPrice + 1),
      bestBid_(noBid_),
      bestAsk_(noAsk_),
      pool_(config.maxOrders),
      orders_(config.maxOrders),
      listener_(listener) {
    if (config.minPrice < 1 || config.maxPrice < config.minPrice) {
        throw std::invalid_argument("BookConfig needs 1 <= minPrice <= maxPrice");
    }
    if (config.maxOrders == 0) {
        throw std::invalid_argument("BookConfig needs maxOrders > 0");
    }
    const auto levelCount = static_cast<std::size_t>(maxPrice_ - minPrice_ + 1);
    bids_.resize(levelCount);
    asks_.resize(levelCount);
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool OrderBook::addLimit(OrderId id, Side side, Price price, Quantity quantity, TimeInForce tif) {
    if (!checkNewOrder(id, quantity)) {
        return false;
    }
    if (!inRange(price)) {
        listener_.onRejected(id, RejectReason::PriceOutOfRange);
        return false;
    }
    // Be conservative: a GTC order might need to rest, so require a free slot
    // up front rather than discovering the pool is full halfway through.
    if (tif == TimeInForce::GTC && pool_.available() == 0) {
        listener_.onRejected(id, RejectReason::PoolExhausted);
        return false;
    }

    listener_.onAccepted(id);

    if (tif == TimeInForce::FOK && !canFill(side, price, quantity)) {
        listener_.onCancelled(id, quantity);
        return true;
    }

    const Quantity remaining = match(id, side, price, quantity);
    if (remaining == 0) {
        return true;
    }
    if (tif == TimeInForce::GTC) {
        rest(id, side, price, remaining);
    } else {
        listener_.onCancelled(id, remaining);  // IOC remainder (FOK never gets here)
    }
    return true;
}

bool OrderBook::addMarket(OrderId id, Side side, Quantity quantity) {
    if (!checkNewOrder(id, quantity)) {
        return false;
    }
    listener_.onAccepted(id);

    // A market order is a limit order at the worst possible price that never rests.
    const Price limit = side == Side::Buy ? maxPrice_ : minPrice_;
    const Quantity remaining = match(id, side, limit, quantity);
    if (remaining > 0) {
        listener_.onCancelled(id, remaining);
    }
    return true;
}

bool OrderBook::cancel(OrderId id) {
    Order** found = orders_.find(id);
    if (found == nullptr) {
        listener_.onRejected(id, RejectReason::UnknownOrder);
        return false;
    }
    Order* order = *found;
    const Quantity remaining = order->remaining;
    remove(order);
    listener_.onCancelled(id, remaining);
    return true;
}

bool OrderBook::modify(OrderId id, Price newPrice, Quantity newQuantity) {
    Order** found = orders_.find(id);
    if (found == nullptr) {
        listener_.onRejected(id, RejectReason::UnknownOrder);
        return false;
    }
    if (newQuantity == 0) {
        return cancel(id);
    }
    if (!inRange(newPrice)) {
        listener_.onRejected(id, RejectReason::PriceOutOfRange);
        return false;
    }

    Order* order = *found;

    // Reducing size at the same price does not hurt anyone queued behind, so
    // the order keeps its place in the queue.
    if (newPrice == order->price && newQuantity <= order->remaining) {
        PriceLevel& level = levelAt(order->side, order->price);
        level.totalQuantity -= order->remaining - newQuantity;
        order->remaining = newQuantity;
        listener_.onModified(id, newPrice, newQuantity);
        return true;
    }

    // Otherwise: cancel-replace. Remove the old order, then treat the new
    // version like a fresh GTC limit order (it may trade, then rests at the back).
    const Side side = order->side;
    remove(order);
    listener_.onModified(id, newPrice, newQuantity);

    const Quantity remaining = match(id, side, newPrice, newQuantity);
    if (remaining > 0) {
        rest(id, side, newPrice, remaining);  // cannot fail: remove() freed a slot
    }
    return true;
}

std::optional<Price> OrderBook::bestBid() const noexcept {
    if (bestBid_ == noBid_) {
        return std::nullopt;
    }
    return bestBid_;
}

std::optional<Price> OrderBook::bestAsk() const noexcept {
    if (bestAsk_ == noAsk_) {
        return std::nullopt;
    }
    return bestAsk_;
}

std::uint64_t OrderBook::volumeAt(Side side, Price price) const noexcept {
    if (!inRange(price)) {
        return 0;
    }
    return levelAt(side, price).totalQuantity;
}

std::vector<LevelInfo> OrderBook::depth(Side side, std::size_t maxLevels) const {
    std::vector<LevelInfo> result;
    if (side == Side::Buy) {
        for (Price p = bestBid_; p >= minPrice_ && result.size() < maxLevels; --p) {
            const PriceLevel& level = levelAt(side, p);
            if (!level.empty()) {
                result.push_back({p, level.totalQuantity, level.orderCount});
            }
        }
    } else {
        for (Price p = bestAsk_; p <= maxPrice_ && result.size() < maxLevels; ++p) {
            const PriceLevel& level = levelAt(side, p);
            if (!level.empty()) {
                result.push_back({p, level.totalQuantity, level.orderCount});
            }
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// Matching
// ---------------------------------------------------------------------------

bool OrderBook::checkNewOrder(OrderId id, Quantity quantity) {
    if (id == OrderIdMap<Order*>::kEmptyKey) {
        listener_.onRejected(id, RejectReason::InvalidOrderId);
        return false;
    }
    if (quantity == 0) {
        listener_.onRejected(id, RejectReason::InvalidQuantity);
        return false;
    }
    if (orders_.find(id) != nullptr) {
        listener_.onRejected(id, RejectReason::DuplicateOrderId);
        return false;
    }
    return true;
}

Quantity OrderBook::match(OrderId id, Side side, Price limit, Quantity quantity) {
    const Side restingSide = opposite(side);

    while (quantity > 0 && crosses(side, limit)) {
        const Price price = side == Side::Buy ? bestAsk_ : bestBid_;
        PriceLevel& level = levelAt(restingSide, price);
        Order* resting = level.head;  // oldest order at the best price: time priority

        const Quantity fill = std::min(quantity, resting->remaining);
        quantity -= fill;
        resting->remaining -= fill;
        level.totalQuantity -= fill;

        listener_.onTrade(Trade{id, resting->id, price, fill, side});

        if (resting->remaining == 0) {
            remove(resting);  // also moves the best price on if the level emptied
        }
    }
    return quantity;
}

bool OrderBook::canFill(Side side, Price limit, Quantity quantity) const noexcept {
    std::uint64_t available = 0;
    if (side == Side::Buy) {
        for (Price p = bestAsk_; p <= limit && p <= maxPrice_; ++p) {
            available += levelAt(Side::Sell, p).totalQuantity;
            if (available >= quantity) {
                return true;
            }
        }
    } else {
        for (Price p = bestBid_; p >= limit && p >= minPrice_; --p) {
            available += levelAt(Side::Buy, p).totalQuantity;
            if (available >= quantity) {
                return true;
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Book maintenance
// ---------------------------------------------------------------------------

void OrderBook::rest(OrderId id, Side side, Price price, Quantity quantity) {
    Order* order = pool_.allocate();
    order->id = id;
    order->price = price;
    order->remaining = quantity;
    order->side = side;

    // Append at the tail: newest order, lowest time priority at this price.
    PriceLevel& level = levelAt(side, price);
    order->prev = level.tail;
    order->next = nullptr;
    if (level.tail != nullptr) {
        level.tail->next = order;
    } else {
        level.head = order;
    }
    level.tail = order;
    level.totalQuantity += quantity;
    ++level.orderCount;

    orders_.insert(id, order);

    if (side == Side::Buy) {
        ++bidOrderCount_;
        bestBid_ = std::max(bestBid_, price);
    } else {
        ++askOrderCount_;
        bestAsk_ = std::min(bestAsk_, price);
    }
}

void OrderBook::remove(Order* order) {
    PriceLevel& level = levelAt(order->side, order->price);

    // O(1) unlink from the doubly-linked queue.
    if (order->prev != nullptr) {
        order->prev->next = order->next;
    } else {
        level.head = order->next;
    }
    if (order->next != nullptr) {
        order->next->prev = order->prev;
    } else {
        level.tail = order->prev;
    }
    level.totalQuantity -= order->remaining;
    --level.orderCount;

    const Side side = order->side;
    const Price price = order->price;
    orders_.erase(order->id);
    pool_.release(order);

    if (side == Side::Buy) {
        --bidOrderCount_;
        if (level.empty() && price == bestBid_) {
            refreshBestBid();
        }
    } else {
        --askOrderCount_;
        if (level.empty() && price == bestAsk_) {
            refreshBestAsk();
        }
    }
}

void OrderBook::refreshBestBid() noexcept {
    if (bidOrderCount_ == 0) {
        bestBid_ = noBid_;
        return;
    }
    // Some bid exists below the old best, so this scan always stops in range.
    while (levelAt(Side::Buy, bestBid_).empty()) {
        --bestBid_;
    }
}

void OrderBook::refreshBestAsk() noexcept {
    if (askOrderCount_ == 0) {
        bestAsk_ = noAsk_;
        return;
    }
    while (levelAt(Side::Sell, bestAsk_).empty()) {
        ++bestAsk_;
    }
}

PriceLevel& OrderBook::levelAt(Side side, Price price) noexcept {
    const auto index = static_cast<std::size_t>(price - minPrice_);
    return side == Side::Buy ? bids_[index] : asks_[index];
}

const PriceLevel& OrderBook::levelAt(Side side, Price price) const noexcept {
    const auto index = static_cast<std::size_t>(price - minPrice_);
    return side == Side::Buy ? bids_[index] : asks_[index];
}

// ---------------------------------------------------------------------------
// Invariant checking (tests and debugging)
// ---------------------------------------------------------------------------

std::string OrderBook::validate() const {
    std::size_t seenOrders = 0;
    std::size_t seenBids = 0;
    std::size_t seenAsks = 0;
    Price highestBid = noBid_;
    Price lowestAsk = noAsk_;

    for (Price p = minPrice_; p <= maxPrice_; ++p) {
        for (const Side side : {Side::Buy, Side::Sell}) {
            const PriceLevel& level = levelAt(side, p);
            const std::string where =
                std::string(toString(side)) + " level " + std::to_string(p) + ": ";

            std::uint64_t total = 0;
            std::uint32_t count = 0;
            const Order* prev = nullptr;
            for (const Order* o = level.head; o != nullptr; o = o->next) {
                if (o->prev != prev) return where + "broken prev link";
                if (o->price != p) return where + "order has wrong price";
                if (o->side != side) return where + "order has wrong side";
                if (o->remaining == 0) return where + "resting order with zero quantity";
                Order* const* mapped = orders_.find(o->id);
                if (mapped == nullptr || *mapped != o) return where + "order missing from id map";
                total += o->remaining;
                ++count;
                prev = o;
            }
            if (level.tail != prev) return where + "tail does not point at last order";
            if (total != level.totalQuantity) return where + "cached totalQuantity is wrong";
            if (count != level.orderCount) return where + "cached orderCount is wrong";

            if (count > 0) {
                if (side == Side::Buy) {
                    highestBid = p;
                    seenBids += count;
                } else {
                    if (lowestAsk == noAsk_) lowestAsk = p;
                    seenAsks += count;
                }
            }
            seenOrders += count;
        }
    }

    if (bestBid_ != highestBid) return "bestBid is " + std::to_string(bestBid_) + ", expected " + std::to_string(highestBid);
    if (bestAsk_ != lowestAsk) return "bestAsk is " + std::to_string(bestAsk_) + ", expected " + std::to_string(lowestAsk);
    if (bestBid_ != noBid_ && bestAsk_ != noAsk_ && bestBid_ >= bestAsk_) return "book is crossed";
    if (seenBids != bidOrderCount_) return "bid order count is wrong";
    if (seenAsks != askOrderCount_) return "ask order count is wrong";
    if (seenOrders != orders_.size()) return "id map size does not match resting orders";
    if (seenOrders != pool_.inUse()) return "pool usage does not match resting orders";
    return {};
}

}  // namespace ob
