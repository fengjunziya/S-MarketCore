#pragma once

#include "depth.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace marketcore {

struct HttpProxy {
    std::string host;
    std::string port;
};

struct FeedConfig {
    std::string product = "BTC-USD";
    std::string host = "ws-feed.exchange.coinbase.com";
    std::string port = "443";
    std::string ca_file;
    std::uint64_t update_limit = 0; // Zero means run until interrupted.
    std::optional<ProductIncrements> increments; // Enable typed depth at the protocol boundary.
    std::optional<HttpProxy> proxy;
    std::uint64_t max_connect_attempts = 0; // Consecutive sessions without a synchronized book; zero is unlimited.
};

enum class MessageType { snapshot, update };

struct MarketMessage {
    MessageType type;
    std::uint64_t session;
    std::uint64_t receive_index;
    std::int64_t received_us; // Local UTC Unix time at completion of the read.
    std::string raw;
    std::optional<NormalizedDepth> depth;
};

struct FeedSink {
    std::function<void(const MarketMessage&)> on_message;
    std::function<void(std::uint64_t, std::string_view)> on_session_end;
};

class RecordingWriter;
class HealthMonitor;
void run_feed(const FeedConfig& config, const FeedSink& sink, RecordingWriter* recorder = nullptr,
              HealthMonitor* monitor = nullptr);
std::string normalized_json(const MarketMessage& message);

} // namespace marketcore
