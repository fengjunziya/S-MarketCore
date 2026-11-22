#pragma once

#include "feed.hpp"

#include <stdexcept>
#include <vector>

namespace marketcore {

class SubscriptionRejected : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

std::string subscribe_request(const std::string& product);

// One instance per WebSocket connection. All callbacks are synchronous and ordered.
class Subscription {
public:
    Subscription(const std::string& product, std::uint64_t session, const FeedSink& sink)
        : product_(product), session_(session), sink_(sink) {}

    enum class Control { none, confirmed, heartbeat };
    Control receive(std::string raw, std::uint64_t index, std::int64_t received_us);
    bool ready() const { return confirmed_ && snapshot_seen_; }

private:
    const std::string& product_;
    std::uint64_t session_;
    const FeedSink& sink_;
    bool confirmed_ = false;
    bool snapshot_seen_ = false;
    std::vector<MarketMessage> pending_;
    std::size_t pending_bytes_ = 0;
};

} // namespace marketcore
