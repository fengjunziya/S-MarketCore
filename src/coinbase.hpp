#pragma once

#include "feed.hpp"

#include <boost/json/fwd.hpp>

#include <exception>
#include <stdexcept>
#include <utility>
#include <vector>

namespace marketcore {

inline constexpr std::size_t max_frame_bytes = 32 * 1024 * 1024;

// A confirmation may release more buffered updates than the caller requested.
struct DeliveryProgress {
    std::uint64_t limit;
    std::uint64_t updates = 0;
    std::exception_ptr output_failure{};
    bool finished() const { return limit && updates >= limit; }
    FeedSink wrap(const FeedSink& sink);
};

class SubscriptionRejected : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

std::string subscribe_request(const std::string& product);
std::optional<ProductIncrements> coinbase_increments(std::string_view product);
NormalizedDepth normalize_depth(const boost::json::object& object, MessageType type,
                                const std::string& product, const ProductIncrements& increments);

// One instance per WebSocket connection. All callbacks are synchronous and ordered.
class Subscription {
public:
    Subscription(const std::string& product, std::uint64_t session, const FeedSink& sink,
                 std::optional<ProductIncrements> increments = std::nullopt)
        : product_(product), session_(session), sink_(sink), increments_(std::move(increments)) {}

    enum class Control { none, confirmed, heartbeat };
    Control receive(std::string raw, std::uint64_t index, std::int64_t received_us);
    bool ready() const { return confirmed_ && snapshot_seen_; }

private:
    const std::string& product_;
    std::uint64_t session_;
    const FeedSink& sink_;
    std::optional<ProductIncrements> increments_;
    bool confirmed_ = false;
    bool snapshot_seen_ = false;
    std::vector<MarketMessage> pending_;
    std::size_t pending_bytes_ = 0;
};

} // namespace marketcore
