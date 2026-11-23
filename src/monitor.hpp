#pragma once

#include "order_book.hpp"

#include <chrono>
#include <iosfwd>

namespace marketcore {

enum class MonitorSource { live, recording, replay };

// Called only by the feed event loop or the single replay thread.
class HealthMonitor {
public:
    HealthMonitor(const FeedConfig& config, std::chrono::milliseconds interval, MonitorSource source, std::ostream& out);
    std::chrono::milliseconds interval() const { return interval_; }
    void replay_time(std::int64_t elapsed_us) { replay_us_ = elapsed_us; }
    std::optional<std::int64_t> idle_deadline_before(std::int64_t elapsed_us) const;
    void begin_session(std::uint64_t session, bool connecting);
    void subscribed();
    void received(std::uint64_t index, std::int64_t received_us);
    void applied(const MarketMessage& message);
    void processed(bool ready, bool heartbeat, std::size_t pending, std::size_t pending_bytes, bool limit_reached);
    void rejected_input(std::string_view reason, bool protocol_error);
    void end_session(std::uint64_t session, std::string_view reason);
    void timer_sample(std::optional<std::int64_t> timer_lag_ms = std::nullopt);
    void recording_finished();
    void recording_failed(std::string_view detail, bool file_error = true);

private:
    struct Receipt { std::int64_t wall_us, elapsed_us; };
    std::int64_t now_us() const;
    void reset_session(std::uint64_t session);
    void freeze_book();
    void close_input(std::string_view reason);
    void publish(std::string_view event);

    OrderBook book_;
    std::optional<BookView> frozen_;
    std::chrono::milliseconds interval_;
    MonitorSource source_;
    std::ostream& out_;
    std::chrono::steady_clock::time_point origin_ = std::chrono::steady_clock::now();
    std::int64_t replay_us_ = 0, last_report_us_ = 0;
    std::optional<std::int64_t> timer_lag_ms_;
    std::string_view connection_ = "disconnected", recording_;
    std::string reason_, recording_error_;
    std::optional<Receipt> last_frame_, last_heartbeat_;
    std::uint64_t session_ = 0, last_index_ = 0, reconnects_ = 0;
    std::uint64_t frames_ = 0, snapshots_ = 0, updates_ = 0, heartbeats_ = 0;
    std::uint64_t parse_errors_ = 0, protocol_errors_ = 0;
    std::size_t pending_ = 0, pending_bytes_ = 0, peak_pending_ = 0, peak_pending_bytes_ = 0;
};

} // namespace marketcore
