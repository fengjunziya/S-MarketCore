#include "coinbase.hpp"
#include "features.hpp"
#include "recording.hpp"

#include <boost/json.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace marketcore;
namespace json = boost::json;
using Clock = std::chrono::steady_clock;
using Ns = std::chrono::nanoseconds;

struct Frame {
    MarketMessage input;  // Owns the original JSON. Typed levels are rebuilt on every pass.
    FeatureSnapshot expected;
};

struct Session {
    std::vector<Frame> frames;
    std::vector<DepthLevel> final_bids, final_asks;
    FeatureSnapshot end_features;
    std::string end_reason;
};

struct Workload {
    FeedConfig config;
    std::vector<Session> sessions;
    std::size_t snapshots = 0, updates = 0, snapshot_levels = 0, update_levels = 0;
};

Workload load_recording(const std::filesystem::path& path) {
    RecordingReader reader(path);
    Workload data;
    data.config = reader.config();
    if (!data.config.increments) throw std::runtime_error("recording has no product increments");
    OrderBook book(data.config.product, *data.config.increments);
    std::vector<Frame> frames;
    const FeedSink sink{
        [&](const MarketMessage& message) {
            if (!book.apply(message)) throw std::runtime_error("reference book rejected an admitted batch");
            frames.push_back({{message.type, message.session, message.receive_index, message.received_us,
                               message.raw, std::nullopt}, calculate_features(book)});
            if (message.type == MessageType::snapshot) {
                ++data.snapshots;
                data.snapshot_levels += message.depth->levels.size();
            } else {
                ++data.updates;
                data.update_levels += message.depth->levels.size();
            }
        },
        [&](std::uint64_t id, std::string_view reason) {
            auto full = book.top(std::numeric_limits<std::size_t>::max());
            book.end_session(id);
            data.sessions.push_back({std::move(frames), std::move(full.bids), std::move(full.asks),
                                     calculate_features(book), std::string(reason)});
            frames.clear();
        }
    };
    reader.play(sink, ReplayPace::fast, true);
    if (data.snapshots == 0) throw std::runtime_error("recording contains no admitted snapshot");
    return data;
}

struct Sample {
    Ns parse, normalize, apply, features, total;
};

struct Profile {
    std::vector<Sample> snapshots, updates;
};

void process(const Frame& frame, const FeedConfig& config, OrderBook& book, Sample* sample) {
    const auto& raw = frame.input;
    Clock::time_point start, parsed, normalized, applied;
    if (sample) start = Clock::now();
    const auto document = json::parse(raw.raw);
    if (sample) parsed = Clock::now();
    MarketMessage typed{raw.type, raw.session, raw.receive_index, raw.received_us, {},
                        normalize_depth(document.as_object(), raw.type, config.product, *config.increments)};
    if (sample) normalized = Clock::now();
    if (!book.apply(typed)) throw std::runtime_error("benchmark book rejected an admitted batch");
    if (sample) applied = Clock::now();
    const auto feature = calculate_features(book);
    if (sample) {
        const auto done = Clock::now();
        *sample = {std::chrono::duration_cast<Ns>(parsed - start), std::chrono::duration_cast<Ns>(normalized - parsed),
                   std::chrono::duration_cast<Ns>(applied - normalized), std::chrono::duration_cast<Ns>(done - applied),
                   std::chrono::duration_cast<Ns>(done - start)};
    }
    if (feature.result != frame.expected.result) {
        throw std::runtime_error("feature mismatch at session " + std::to_string(raw.session) +
                                 " frame " + std::to_string(raw.receive_index));
    }
}

// Throughput uses wall time around contiguous update blocks, including cleanup and the result check.
// A fresh book is warmed by the actual snapshot independently in every pass.
Ns run_pass(const Workload& data, Profile* profile) {
    Ns update_wall{};
    for (const auto& session : data.sessions) {
        OrderBook book(data.config.product, *data.config.increments);
        auto first = session.frames.begin();
        while (first != session.frames.end()) {
            const auto type = first->input.type;
            const auto last = std::find_if(first, session.frames.end(), [type](const Frame& f) {
                return f.input.type != type;
            });
            const auto start = Clock::now();
            for (; first != last; ++first) {
                if (profile) {
                    Sample sample;
                    process(*first, data.config, book, &sample);
                    auto& samples = type == MessageType::snapshot ? profile->snapshots : profile->updates;
                    samples.push_back(sample);
                } else {
                    process(*first, data.config, book, nullptr);
                }
            }
            if (type == MessageType::update) update_wall += std::chrono::duration_cast<Ns>(Clock::now() - start);
        }
        const auto full = book.top(std::numeric_limits<std::size_t>::max());
        if (full.bids != session.final_bids || full.asks != session.final_asks) {
            throw std::runtime_error("full session-end book differs from reference");
        }
    }
    return update_wall;
}

double nearest_rank(const std::vector<double>& sorted, std::size_t pct) {
    return sorted[(sorted.size() * pct + 99) / 100 - 1];
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const auto middle = values.size() / 2;
    if (values.size() % 2) return values[middle];
    return (values[middle - 1] + values[middle]) / 2;
}

// Format precomputed results separately, including each stale session-end row.
std::size_t format_pass(const Workload& data) {
    std::size_t bytes = 0;
    for (const auto& session : data.sessions) {
        for (const auto& frame : session.frames) bytes += features_json(frame.expected).size() + 1;
        bytes += features_json(session.end_features, session.end_reason).size() + 1;
    }
    return bytes;  // UTF-8 and one LF per row.
}

json::value latency(const std::vector<Sample>& samples) {
    if (samples.empty()) return nullptr;
    const auto stats = [&](Ns Sample::*stage) {
        std::vector<double> us;
        us.reserve(samples.size());
        for (const auto& sample : samples) us.push_back(std::chrono::duration<double, std::micro>(sample.*stage).count());
        std::sort(us.begin(), us.end());
        return json::object{{"p50", nearest_rank(us, 50)}, {"p99", nearest_rank(us, 99)}};
    };
    return json::object{{"samples", samples.size()}, {"parse", stats(&Sample::parse)},
                        {"normalize", stats(&Sample::normalize)}, {"apply", stats(&Sample::apply)},
                        {"features", stats(&Sample::features)}, {"total", stats(&Sample::total)}};
}

json::object benchmark(const std::filesystem::path& path, int runs) {
    const auto data = load_recording(path);
    run_pass(data, nullptr);
    Profile profile;
    profile.snapshots.reserve(data.snapshots * runs);
    profile.updates.reserve(data.updates * runs);
    std::vector<double> rates;
    json::array pass_rates;
    for (int i = 0; i < runs; ++i) {
        run_pass(data, &profile);
        const auto wall = run_pass(data, nullptr);
        if (data.updates) {
            if (wall.count() <= 0) throw std::runtime_error("elapsed update time is below clock resolution");
            const double rate = static_cast<double>(data.updates) / std::chrono::duration<double>(wall).count();
            rates.push_back(rate);
            pass_rates.push_back(rate);
        }
    }
    const auto formatted_bytes = format_pass(data);
    std::vector<double> format_ms;
    for (int i = 0; i < runs; ++i) {
        const auto start = Clock::now();
        const auto bytes = format_pass(data);
        const auto elapsed = Clock::now() - start;
        if (bytes != formatted_bytes) throw std::runtime_error("inconsistent formatted output size");
        format_ms.push_back(std::chrono::duration<double, std::milli>(elapsed).count());
    }
    return {{"build_config", MARKETCORE_BENCH_CONFIG}, {"compiler", MARKETCORE_BENCH_COMPILER},
            {"product", data.config.product}, {"sessions", data.sessions.size()}, {"snapshots", data.snapshots},
            {"updates", data.updates}, {"snapshot_levels", data.snapshot_levels}, {"update_levels", data.update_levels},
            {"warmup_runs", 1}, {"runs", runs}, {"snapshot_us", latency(profile.snapshots)}, {"update_us", latency(profile.updates)},
            {"updates_per_second", rates.empty() ? json::value(nullptr) : json::value(median(rates))},
            {"updates_per_second_by_run", std::move(pass_rates)},
            {"formatted_rows", data.snapshots + data.updates + data.sessions.size()},
            {"formatted_bytes_lf", formatted_bytes}, {"format_features_ms", median(format_ms)}};
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--help") {
            std::cout << "marketcore-bench RECORDING.jsonl [--runs N]\n";
            return 0;
        }
        int runs = 7;
        if (argc != 2) {
            if (argc != 4 || std::string_view(argv[2]) != "--runs") throw std::invalid_argument("expected RECORDING.jsonl [--runs N]");
            const std::string_view arg = argv[3];
            const auto [end, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), runs);
            if (ec != std::errc{} || end != arg.data() + arg.size() || runs <= 0) throw std::invalid_argument("--runs expects a positive integer");
        }
        std::cout << boost::json::serialize(benchmark(argv[1], runs)) << '\n';
        return std::cout ? 0 : 1;
    } catch (const std::exception& ex) {
        std::cerr << "marketcore-bench: " << ex.what() << '\n';
        return 1;
    }
}
