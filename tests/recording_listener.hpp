#pragma once

#include <utility>
#include <vector>

#include "ob/events.hpp"

namespace ob::testing {

// Records every event so tests can assert on exactly what the book reported.
class RecordingListener : public EventListener {
public:
    void onAccepted(OrderId id) override { accepted.push_back(id); }
    void onRejected(OrderId id, RejectReason reason) override { rejected.emplace_back(id, reason); }
    void onTrade(const Trade& trade) override { trades.push_back(trade); }
    void onCancelled(OrderId id, Quantity remaining) override { cancelled.emplace_back(id, remaining); }
    void onModified(OrderId id, Price, Quantity) override { modified.push_back(id); }

    void clear() {
        accepted.clear();
        rejected.clear();
        trades.clear();
        cancelled.clear();
        modified.clear();
    }

    std::vector<OrderId> accepted;
    std::vector<std::pair<OrderId, RejectReason>> rejected;
    std::vector<Trade> trades;
    std::vector<std::pair<OrderId, Quantity>> cancelled;
    std::vector<OrderId> modified;
};

}  // namespace ob::testing
