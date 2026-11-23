#include "monitor.hpp"
#include "features.hpp"

#include <boost/json.hpp>
#include <algorithm>
#include <ostream>

namespace marketcore {
namespace json = boost::json;

HealthMonitor::HealthMonitor(const FeedConfig& config, std::chrono::milliseconds interval,
                             MonitorSource source, std::ostream& out)
    : book_(config.product, config.increments.value()), interval_(interval), source_(source), out_(out),
      recording_(source == MonitorSource::replay ? "reading" : source == MonitorSource::recording ? "writing" : "off") {
    if (interval.count() <= 0) throw std::invalid_argument("monitor interval must be positive");
}

std::int64_t HealthMonitor::now_us() const {
    if (source_ == MonitorSource::replay) return replay_us_;
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - origin_).count();
}

void HealthMonitor::reset_session(std::uint64_t session) {
    if (session_ != 0) ++reconnects_;
    session_ = session;
    book_.begin_session(session);
    frozen_.reset();
    last_frame_.reset();
    last_heartbeat_.reset();
    last_index_ = 0;
    pending_ = pending_bytes_ = 0;
    reason_.clear();
}

void HealthMonitor::begin_session(std::uint64_t session, bool connecting) {
    reset_session(session);
    connection_ = connecting ? "connecting" : "syncing";
    publish("session_start");
}

void HealthMonitor::subscribed() {
    connection_ = "syncing";
    publish("subscribed");
}

void HealthMonitor::received(std::uint64_t index, std::int64_t received_us) {
    ++frames_;
    last_index_ = index;
    last_frame_ = Receipt{received_us, now_us()};
}

void HealthMonitor::applied(const MarketMessage& message) {
    if (book_.apply(message)) {
        if (message.type == MessageType::snapshot) ++snapshots_;
        else ++updates_;
    }
}

void HealthMonitor::processed(bool ready, bool heartbeat, std::size_t pending, std::size_t pending_bytes, bool limit_reached) {
    pending_ = pending;
    pending_bytes_ = pending_bytes;
    peak_pending_ = std::max(peak_pending_, pending);
    peak_pending_bytes_ = std::max(peak_pending_bytes_, pending_bytes);
    if (heartbeat) {
        ++heartbeats_;
        last_heartbeat_ = last_frame_;
    }
    if (ready && connection_ != "ready") {
        connection_ = "ready";
        publish("ready");
    } else if (limit_reached) {
        publish("update_limit");
    } else if (source_ == MonitorSource::replay && (now_us() - last_report_us_) / 1000 >= interval_.count()) {
        publish("sample");
    }
    // The final applied quotes were just published. No more reads occur during the close handshake.
    if (limit_reached) close_input("requested updates received");
}

void HealthMonitor::freeze_book() {
    if (!frozen_) {
        frozen_ = book_.top();
        frozen_->state = BookState::stale;
        book_.end_session(session_);
    }
    pending_ = pending_bytes_ = 0;
}

void HealthMonitor::rejected_input(std::string_view reason, bool protocol_error) {
    if (protocol_error) ++protocol_errors_;
    else ++parse_errors_;
    close_input(reason);
}

void HealthMonitor::close_input(std::string_view reason) {
    freeze_book();
    connection_ = "closing";
    reason_ = reason;
}

void HealthMonitor::end_session(std::uint64_t session, std::string_view reason) {
    // Version 1 recordings can end a failed connection before its first text message.
    if (session != session_) reset_session(session);
    freeze_book();
    connection_ = "disconnected";
    reason_ = reason;
    publish("session_end");
}

std::optional<std::int64_t> HealthMonitor::idle_deadline_before(std::int64_t elapsed_us) const {
    if ((elapsed_us - last_report_us_) / 1000 < interval_.count()) return std::nullopt;
    // The comparison above guarantees the sum is within the next recorded timestamp.
    const auto due = last_report_us_ + interval_.count() * 1000;
    if (due <= replay_us_ || due == elapsed_us) return std::nullopt;
    return due;
}

void HealthMonitor::timer_sample(std::optional<std::int64_t> timer_lag_ms) {
    timer_lag_ms_ = timer_lag_ms;
    publish("sample");
}

void HealthMonitor::recording_finished() {
    recording_ = source_ == MonitorSource::replay ? "verified" : "complete";
    publish("recording_end");
}

void HealthMonitor::recording_failed(std::string_view detail, bool file_error) {
    if (recording_ == "complete" || !out_) return;
    if (source_ == MonitorSource::replay) recording_ = file_error ? "invalid" : "unverified";
    else recording_ = "incomplete";
    recording_error_ = detail;
    if (source_ == MonitorSource::replay && (!frozen_ || connection_ != "disconnected")) {
        freeze_book();
        connection_ = "unknown";
    }
    publish(file_error ? "recording_error" : "view_error");
}

void HealthMonitor::publish(std::string_view event) {
    const auto now = now_us();
    auto row = frozen_ ? monitor_book_fields(*frozen_) : monitor_book_fields(book_.top());
    row["type"] = "monitor";
    row["event"] = event;
    row["source"] = source_ == MonitorSource::replay ? "replay" : "live";
    row["connection_state"] = connection_;
    row["recording_state"] = recording_;
    row["recording_error"] = recording_error_.empty() ? json::value(nullptr) : json::value(recording_error_);
    row["reason"] = reason_.empty() ? json::value(nullptr) : json::value(reason_);
    row["elapsed_us"] = now;
    row["last_receive_index"] = last_frame_ ? json::value(last_index_) : json::value(nullptr);
    row["last_received_us"] = last_frame_ ? json::value(last_frame_->wall_us) : json::value(nullptr);
    row["last_heartbeat_us"] = last_heartbeat_ ? json::value(last_heartbeat_->wall_us) : json::value(nullptr);
    const auto age_ms = [&](const std::optional<Receipt>& time) -> json::value {
        if (!time) return nullptr;
        return (now - time->elapsed_us) / 1000;
    };
    row["receive_age_ms"] = age_ms(last_frame_);
    row["heartbeat_age_ms"] = age_ms(last_heartbeat_);
    row["timer_lag_ms"] = timer_lag_ms_ ? json::value(*timer_lag_ms_) : json::value(nullptr);
    row["frames_received"] = frames_;
    row["snapshots_applied"] = snapshots_;
    row["updates_applied"] = updates_;
    row["heartbeats"] = heartbeats_;
    row["reconnects"] = reconnects_;
    row["parse_errors"] = parse_errors_;
    row["protocol_errors"] = protocol_errors_;
    row["pending_messages"] = pending_;
    row["pending_bytes"] = pending_bytes_;
    row["peak_pending_messages"] = peak_pending_;
    row["peak_pending_bytes"] = peak_pending_bytes_;
    out_ << json::serialize(row) << '\n' << std::flush;
    if (!out_) throw std::ios_base::failure("monitor output failed");
    last_report_us_ = now;
}

} // namespace marketcore
