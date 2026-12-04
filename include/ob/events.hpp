#pragma once

#include "ob/types.hpp"

namespace ob {

// One execution between an incoming (aggressor) order and a resting order.
// The trade always happens at the resting order's price.
struct Trade {
    OrderId aggressorId;
    OrderId restingId;
    Price price;
    Quantity quantity;
    Side aggressorSide;
};

// Callback interface the book reports to. Every method has an empty default,
// so a listener only overrides what it cares about.
//
// Callbacks run synchronously inside the book call that caused them, so a
// listener must not call back into the same OrderBook.
//
// Event order for one incoming order: onAccepted, then zero or more onTrade,
// then onCancelled if an IOC/FOK/market remainder was killed.
class EventListener {
public:
    virtual ~EventListener() = default;

    virtual void onAccepted(OrderId /*id*/) {}
    virtual void onRejected(OrderId /*id*/, RejectReason /*reason*/) {}
    virtual void onTrade(const Trade& /*trade*/) {}
    virtual void onCancelled(OrderId /*id*/, Quantity /*remaining*/) {}
    virtual void onModified(OrderId /*id*/, Price /*newPrice*/, Quantity /*newQuantity*/) {}
};

// A listener that ignores everything. Handy for benchmarks.
class NullListener final : public EventListener {};

}  // namespace ob
