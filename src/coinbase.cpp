#include "coinbase.hpp"
#include "monitor.hpp"

// Boost.JSON's implementation is compiled into this single translation unit.
#include <boost/json/src.hpp>

#include <utility>

namespace marketcore {
namespace json = boost::json;
namespace {

const json::value& required(const json::object& object, const char* field) {
    if (const auto* value = object.if_contains(field)) return *value;
    throw std::runtime_error(std::string("missing JSON field: ") + field);
}

bool has_product(const json::array& ids, const std::string& product) {
    for (const auto& id : ids) {
        if (id.as_string() == product) return true;
    }
    return false;
}

void verify_confirmation(const json::object& message, const std::string& product) {
    bool depth = false, heartbeat = false;
    for (const auto& channel : required(message, "channels").as_array()) {
        const auto& object = channel.as_object();
        const auto& name = required(object, "name").as_string();
        if (name != "level2_batch" && name != "level2_50" && name != "heartbeat") continue;
        if (!has_product(required(object, "product_ids").as_array(), product)) continue;
        if (name == "heartbeat") heartbeat = true;
        else depth = true;
    }
    if (!depth || !heartbeat) {
        throw SubscriptionRejected("subscriptions did not confirm depth and heartbeat for " + product);
    }
}

std::string server_error(const json::object& message) {
    std::string detail = "Coinbase error";
    for (const auto* key : {"message", "reason"}) {
        if (const auto* value = message.if_contains(key); value && value->is_string()) {
            detail += " | ";
            detail += value->as_string().c_str();
        }
    }
    return detail;
}

} // namespace

FeedSink DeliveryProgress::wrap(const FeedSink& sink, const FeedConfig* depth_view) {
    return {
        [this, &sink, depth_view](const MarketMessage& message) {
            if (finished()) return;
            try {
                const auto publish = [&](const MarketMessage& event) {
                    if (monitor) monitor->applied(event);
                    sink.on_message(event);
                };
                if (depth_view && !message.depth && depth_view->increments) {
                    // Project a raw capture after admission and the recorded delivery limit.
                    auto typed = message;
                    const auto doc = json::parse(message.raw);
                    typed.depth = normalize_depth(doc.as_object(), message.type, depth_view->product, *depth_view->increments);
                    publish(typed);
                } else {
                    publish(message);
                }
            } catch (...) {
                output_failure = std::current_exception();
                throw;
            }
            if (message.type == MessageType::update) ++updates;
        },
        [this, &sink](std::uint64_t session, std::string_view reason) {
            if (monitor) monitor->end_session(session, reason);
            sink.on_session_end(session, reason);
        }
    };
}

Subscription::Control DeliveryProgress::receive(Subscription& subscription, std::string raw,
                                               std::uint64_t index, std::int64_t received_us) {
    if (!monitor) return subscription.receive(std::move(raw), index, received_us);
    Subscription::Control control;
    try {
        control = subscription.receive(std::move(raw), index, received_us);
    } catch (const ProtocolError& error) {
        if (!output_failure) monitor->rejected_input(error.what(), true);
        throw;
    } catch (const std::exception& error) {
        if (!output_failure) monitor->rejected_input(error.what(), false);
        throw;
    }
    try {
        monitor->processed(subscription.ready(), control == Subscription::Control::heartbeat,
                           subscription.pending_messages(), subscription.pending_bytes(), finished());
    } catch (...) {
        output_failure = std::current_exception();
        throw;
    }
    return control;
}

std::string subscribe_request(const std::string& product) {
    json::object message;
    message["type"] = "subscribe";
    message["product_ids"] = json::array{product};
    message["channels"] = json::array{"level2_batch", "heartbeat"};
    return json::serialize(message);
}

Subscription::Control Subscription::receive(std::string raw, std::uint64_t index, std::int64_t received_us) {
    const auto document = json::parse(raw);
    const auto& object = document.as_object();
    const auto& type = required(object, "type").as_string();
    if (type == "error") {
        if (!confirmed_) throw SubscriptionRejected(server_error(object));
        throw ProtocolError(server_error(object));
    }
    if (type == "subscriptions") {
        verify_confirmation(object, product_);
        confirmed_ = true;
        for (const auto& message : pending_) sink_.on_message(message);
        pending_.clear();
        pending_bytes_ = 0;
        return Control::confirmed;
    }
    if (type != "heartbeat" && type != "snapshot" && type != "l2update") return Control::none;
    if (required(object, "product_id").as_string() != product_) return Control::none;
    if (type == "heartbeat") return Control::heartbeat;

    const bool snapshot = type == "snapshot";
    if (!snapshot && !snapshot_seen_) throw ProtocolError("l2update arrived before the session snapshot");
    MarketMessage message{snapshot ? MessageType::snapshot : MessageType::update,
                          session_, index, received_us, std::move(raw), std::nullopt};
    if (increments_) {
        message.depth = normalize_depth(object, message.type, product_, *increments_);
    } else if (snapshot) {
        required(object, "bids").as_array();
        required(object, "asks").as_array();
    } else {
        required(object, "changes").as_array();
    }
    if (snapshot) snapshot_seen_ = true;
    if (confirmed_) {
        sink_.on_message(message);
    } else {
        // The acknowledgement and the initial snapshot may arrive in either order.
        if (pending_.size() >= 64 || message.raw.size() + pending_bytes_ > max_frame_bytes) {
            throw ProtocolError("subscription acknowledgement buffer exhausted");
        }
        pending_bytes_ += message.raw.size();
        pending_.push_back(std::move(message));
    }
    return Control::none;
}

} // namespace marketcore
