#pragma once

#include "feed.hpp"

#include <boost/json/fwd.hpp>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace marketcore {

class RecordingWriter {
public:
    RecordingWriter(const std::filesystem::path& path, const FeedConfig& config);
    void frame(std::uint64_t session, std::uint64_t index, std::int64_t received_us, std::string_view raw);
    void end_session(std::uint64_t session, std::string_view reason, bool input_error);
    void finish();

private:
    void write(const boost::json::object& row);
    std::int64_t elapsed_us() const;
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_;
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
    std::uint64_t frames_ = 0;
    std::uint64_t sessions_ = 0;
};

enum class ReplayPace { fast, realtime };

class RecordingReader {
public:
    explicit RecordingReader(const std::filesystem::path& path);
    const FeedConfig& config() const { return config_; }
    void play(const FeedSink& sink, ReplayPace pace, bool need_depth, HealthMonitor* monitor = nullptr);

private:
    boost::json::object next_row();
    std::runtime_error error_at_line(const std::exception& error) const;
    std::ifstream input_;
    std::uint64_t line_ = 0;
    FeedConfig config_;
    bool validated_depth_ = false;
};

} // namespace marketcore
