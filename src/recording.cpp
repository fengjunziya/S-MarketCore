#include "recording.hpp"
#include "coinbase.hpp"
#include "monitor.hpp"

#include <boost/json.hpp>
#include <array>
#include <cerrno>
#include <system_error>
#include <thread>

namespace marketcore {
namespace json = boost::json;
namespace {
using Clock = std::chrono::steady_clock;
using Micros = std::chrono::microseconds;
constexpr char format_name[] = "marketcore.coinbase.level2";

std::FILE* create_recording(const std::filesystem::path& path) {
    // C11 exclusive create also protects an existing recording from a concurrent writer.
#ifdef _WIN32
    std::FILE* file = nullptr;
    const int error = _wfopen_s(&file, path.c_str(), L"wbx");
#else
    auto* file = std::fopen(path.c_str(), "wbx");
    const int error = errno;
#endif
    if (!file) throw std::system_error(error, std::generic_category(), "cannot create recording " + path.string());
    return file;
}

template<class T>
T integer(const json::object& row, const char* key) {
    const auto& value = row.at(key);
    if (!value.is_int64() && !value.is_uint64()) throw std::runtime_error(std::string("expected integer ") + key);
    return value.to_number<T>();
}

std::string_view string_field(const json::object& row, const char* key) {
    const auto& text = row.at(key).as_string();
    return {text.data(), text.size()};
}

class ReplayClock {
public:
    ReplayClock(ReplayPace pace, HealthMonitor* monitor) : pace_(pace), monitor_(monitor) {}
    void advance(std::int64_t elapsed) {
        if (elapsed < 0 || elapsed < last_) throw std::runtime_error("recording time went backwards");
        if (last_ < 0) {
            first_ = elapsed;
            start_ = Clock::now();
        } else if (monitor_) {
            // Show the first quiet interval. A sparse recording need not print identical books for an entire gap.
            if (const auto due = monitor_->idle_deadline_before(elapsed)) {
                wait_until(*due);
                monitor_->replay_time(*due);
                monitor_->timer_sample();
            }
        }
        wait_until(elapsed);
        if (monitor_) monitor_->replay_time(elapsed);
        last_ = elapsed;
    }
private:
    void wait_until(std::int64_t elapsed) const {
        if (pace_ == ReplayPace::realtime) {
            const Micros offset{elapsed - first_};
            if (offset > std::chrono::duration_cast<Micros>(Clock::time_point::max() - start_)) {
                throw std::runtime_error("replay time exceeds clock range");
            }
            std::this_thread::sleep_until(start_ + offset);
        }
    }
    ReplayPace pace_;
    HealthMonitor* monitor_;
    std::int64_t first_ = 0;
    std::int64_t last_ = -1;
    Clock::time_point start_;
};
} // namespace

RecordingWriter::RecordingWriter(const std::filesystem::path& path, const FeedConfig& config)
    : file_(create_recording(path), &std::fclose) {
    json::object header{{"kind", "header"}, {"format", format_name}, {"version", 1},
                        {"product", config.product}, {"update_limit", config.update_limit},
                        {"validated_depth", config.increments.has_value()},
                        {"price_increment", nullptr}, {"quantity_increment", nullptr}};
    const auto steps = config.increments ? config.increments : coinbase_increments(config.product);
    if (steps) {
        header["price_increment"] = steps->price.text();
        header["quantity_increment"] = steps->quantity.text();
    }
    write(header);
}

std::int64_t RecordingWriter::elapsed_us() const {
    return std::chrono::duration_cast<Micros>(Clock::now() - start_).count();
}

void RecordingWriter::write(const json::object& row) {
    if (!file_) throw std::logic_error("recording is closed");
    auto line = json::serialize(row);
    line.push_back('\n');
    if (std::fwrite(line.data(), 1, line.size(), file_.get()) != line.size() || std::fflush(file_.get()) != 0) {
        throw std::runtime_error("could not write recording");
    }
}

void RecordingWriter::frame(std::uint64_t session, std::uint64_t index, std::int64_t received_us, std::string_view raw) {
    write({{"kind", "frame"}, {"session", session}, {"receive_index", index},
           {"received_us", received_us}, {"elapsed_us", elapsed_us()}, {"raw", raw}});
    ++frames_;
}

void RecordingWriter::end_session(std::uint64_t session, std::string_view reason, bool input_error) {
    write({{"kind", "session_end"}, {"session", session}, {"elapsed_us", elapsed_us()},
           {"reason", reason}, {"input_error", input_error}});
    ++sessions_;
}

void RecordingWriter::finish() {
    write({{"kind", "end"}, {"frames", frames_}, {"sessions", sessions_}});
    if (std::fclose(file_.release()) != 0) throw std::runtime_error("could not close recording");
}

json::object RecordingReader::next_row() {
    ++line_;
    // A raw byte may take six characters as a JSON escape. Bound even a damaged line without a newline.
    constexpr std::size_t max_row_bytes = 6 * max_frame_bytes + 4096;
    std::array<char, 32 * 1024> chunk;
    std::size_t bytes = 0;
    json::stream_parser parser;
    for (;;) {
        input_.getline(chunk.data(), chunk.size());
        if (input_.bad()) throw std::runtime_error("could not read recording");
        if (input_.eof()) throw std::runtime_error("incomplete recording (missing row or final newline)");
        const bool more = input_.fail(); // Buffer filled before the delimiter.
        const auto count = static_cast<std::size_t>(input_.gcount() - (more ? 0 : 1));
        bytes += count;
        if (bytes > max_row_bytes) throw std::runtime_error("recording row exceeds size limit");
        parser.write(chunk.data(), count);
        if (!more) break;
        input_.clear();
    }
    parser.finish();
    auto document = parser.release();
    return std::move(document.as_object());
}

std::runtime_error RecordingReader::error_at_line(const std::exception& error) const {
    return std::runtime_error("recording line " + std::to_string(line_) + ": " + error.what());
}

RecordingReader::RecordingReader(const std::filesystem::path& path) : input_(path, std::ios::binary) {
    if (!input_) throw std::runtime_error("cannot open recording " + path.string());
    try {
        const auto row = next_row();
        if (string_field(row, "kind") != "header" || string_field(row, "format") != format_name ||
            integer<unsigned>(row, "version") != 1) throw std::runtime_error("unsupported recording header");
        config_.product = string_field(row, "product");
        if (config_.product.empty()) throw std::runtime_error("empty recorded product");
        config_.update_limit = integer<std::uint64_t>(row, "update_limit");
        validated_depth_ = row.at("validated_depth").as_bool();
        if (!row.at("price_increment").is_null() || !row.at("quantity_increment").is_null()) {
            config_.increments = ProductIncrements{DecimalIncrement(string_field(row, "price_increment")),
                                                    DecimalIncrement(string_field(row, "quantity_increment"))};
        }
        if (validated_depth_ && !config_.increments) throw std::runtime_error("missing recorded increments");
    } catch (const std::exception& error) {
        throw error_at_line(error);
    }
}

void RecordingReader::play(const FeedSink& sink, ReplayPace pace, bool need_depth, HealthMonitor* monitor) {
    DeliveryProgress progress{config_.update_limit, monitor};
    const auto protocol_steps = validated_depth_ ? config_.increments : std::nullopt;
    const auto delivery = progress.wrap(sink, (need_depth || monitor) ? &config_ : nullptr);
    std::optional<Subscription> subscription;
    ReplayClock clock(pace, monitor);
    std::uint64_t sessions = 0, frames = 0, session_frames = 0;
    std::optional<std::string> input_error;
    try {
        for (;;) {
            const auto row = next_row();
            const auto kind = string_field(row, "kind");
            if (kind == "end") {
                if (session_frames || integer<std::uint64_t>(row, "sessions") != sessions ||
                    integer<std::uint64_t>(row, "frames") != frames) throw std::runtime_error("incomplete recording totals");
                if (input_.peek() != std::char_traits<char>::eof() || input_.bad()) {
                    throw std::runtime_error("unexpected data or read error after recording end");
                }
                if (monitor) monitor->recording_finished();
                return;
            }
            const auto session = integer<std::uint64_t>(row, "session");
            if (session != sessions + 1) throw std::runtime_error("unexpected session number");
            const auto elapsed = integer<std::int64_t>(row, "elapsed_us");
            if (kind == "session_end") {
                if (row.at("input_error").as_bool() != input_error.has_value()) {
                    throw std::runtime_error("recorded and replayed input errors differ: " +
                                             input_error.value_or("replay accepted the recorded frame"));
                }
                const auto reason = string_field(row, "reason");
                clock.advance(elapsed);
                delivery.on_session_end(session, reason);
                subscription.reset();
                session_frames = 0;
                input_error.reset();
                ++sessions;
                continue;
            }
            if (kind != "frame") throw std::runtime_error("unknown recording row kind");
            if (input_error) throw std::runtime_error("expected session end after " + *input_error);
            if (progress.finished()) throw std::runtime_error("unexpected frame after update limit");
            const auto index = integer<std::uint64_t>(row, "receive_index");
            if (index != session_frames + 1) throw std::runtime_error("non-contiguous receive_index");
            const auto us = integer<std::int64_t>(row, "received_us");
            const auto raw = string_field(row, "raw");
            if (raw.size() > max_frame_bytes) throw std::runtime_error("recorded frame exceeds size limit");
            clock.advance(elapsed);
            if (!subscription) {
                subscription.emplace(config_.product, session, delivery, protocol_steps);
                if (monitor) monitor->begin_session(session, false);
            }
            if (monitor) monitor->received(index, us);
            try {
                progress.receive(*subscription, std::string(raw), index, us);
            } catch (const std::exception& error) {
                if (progress.output_failure) std::rethrow_exception(progress.output_failure);
                // A bad exchange frame belongs in the recording. Its session must end next.
                input_error = "frame on line " + std::to_string(line_) + ": " + error.what();
            }
            ++session_frames;
            ++frames;
        }
    } catch (const std::exception& error) {
        auto detail = error_at_line(error);
        if (monitor) monitor->recording_failed(detail.what(), !progress.output_failure);
        throw detail;
    }
}

} // namespace marketcore
