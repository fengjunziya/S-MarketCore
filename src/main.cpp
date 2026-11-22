#include "coinbase.hpp"
#include "features.hpp"

#include <charconv>
#include <iostream>
#include <stdexcept>
#include <system_error>

namespace {
enum class OutputMode { summary, raw, normalized, book, features };

std::optional<OutputMode> output_mode(std::string_view option) {
    if (option == "--raw") return OutputMode::raw;
    if (option == "--normalized") return OutputMode::normalized;
    if (option == "--book") return OutputMode::book;
    if (option == "--features") return OutputMode::features;
    return std::nullopt;
}

std::string render_book(OutputMode mode, const marketcore::OrderBook& book, std::string_view end_reason = {}) {
    if (mode == OutputMode::features) {
        return marketcore::features_json(marketcore::calculate_features(book), end_reason);
    }
    return marketcore::book_json(book.top(), end_reason);
}

std::uint64_t positive_number(std::string_view text, std::string_view option) {
    std::uint64_t value = 0;
    const char* end = text.data() + text.size();
    const auto [next, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || next != end || value == 0) {
        throw std::invalid_argument(std::string(option) + " expects a positive integer");
    }
    return value;
}
} // namespace

int main(int argc, char** argv) {
    try {
        marketcore::FeedConfig config;
        auto mode = OutputMode::summary;
        for (int i = 1; i < argc; ++i) {
            const std::string_view option = argv[i];
            if (option == "--help") {
                std::cout << "marketcore-feed [--product BTC-USD] [--updates N] [--raw | --normalized | --book | --features]\n"
                             "                [--increments PRICE_STEP QUANTITY_STEP]\n"
                             "                [--host HOST] [--port PORT] [--ca-file PEM]\n"
                             "Defaults to a continuous verified WSS connection. Ctrl+C stops it.\n"
                             "--raw writes original exchange JSON. --normalized writes typed depth as JSON.\n"
                             "--book writes the top ten bids and asks per batch and a stale record on session end.\n"
                             "--features writes the spread, mid-price and best-level size imbalance per batch.\n"
                             "Built-in increments cover BTC-USD and ETH-USD. Diagnostics use stderr.\n";
                return 0;
            }
            if (const auto requested = output_mode(option)) {
                if (mode != OutputMode::summary && mode != *requested) {
                    throw std::invalid_argument("choose one of --raw, --normalized, --book and --features");
                }
                mode = *requested;
                continue;
            }
            if (option == "--increments") {
                if (argc - i <= 2) throw std::invalid_argument("--increments expects PRICE_STEP QUANTITY_STEP");
                config.increments = marketcore::ProductIncrements{marketcore::DecimalIncrement{argv[i + 1]},
                                                                   marketcore::DecimalIncrement{argv[i + 2]}};
                i += 2;
                continue;
            }
            if (++i == argc) throw std::invalid_argument("missing value for " + std::string(option));
            const std::string value = argv[i];
            if (value.empty() || value.starts_with("--")) throw std::invalid_argument("missing value for " + std::string(option));
            if (option == "--product") config.product = value;
            else if (option == "--updates") config.update_limit = positive_number(value, option);
            else if (option == "--host") config.host = value;
            else if (option == "--port" && positive_number(value, option) <= 65535) config.port = value;
            else if (option == "--ca-file") config.ca_file = value;
            else throw std::invalid_argument("invalid option or value: " + std::string(option));
        }
        if (mode == OutputMode::raw && config.increments) {
            throw std::invalid_argument("--raw cannot be combined with --increments");
        }
        if (mode != OutputMode::raw && !config.increments) config.increments = marketcore::coinbase_increments(config.product);
        const bool uses_book = mode == OutputMode::book || mode == OutputMode::features;
        if ((mode == OutputMode::normalized || uses_book) && !config.increments) {
            throw std::invalid_argument("specify --increments PRICE_STEP QUANTITY_STEP for " + config.product);
        }
        std::optional<marketcore::OrderBook> book;
        if (uses_book) book.emplace(config.product, *config.increments);

        const marketcore::FeedSink sink{
            [&](const marketcore::MarketMessage& message) {
                if (book) {
                    if (!book->apply(message)) return;
                    std::cout << render_book(mode, *book) << '\n';
                } else if (mode == OutputMode::raw) {
                    std::cout << message.raw << '\n';
                } else if (mode == OutputMode::normalized) {
                    std::cout << marketcore::normalized_json(message) << '\n';
                } else {
                    std::cout << "session=" << message.session << " rx=" << message.receive_index
                              << " type=" << (message.type == marketcore::MessageType::snapshot ? "snapshot" : "l2update")
                              << " product=" << config.product << " bytes=" << message.raw.size()
                              << " received_us=" << message.received_us;
                    if (message.depth) std::cout << " levels=" << message.depth->levels.size();
                    std::cout << '\n';
                }
                std::cout.flush();
                if (!std::cout) throw std::runtime_error("market data output failed");
            },
            [&](std::uint64_t session, std::string_view reason) {
                if (book && book->end_session(session)) {
                    std::cout << render_book(mode, *book, reason) << '\n' << std::flush;
                    if (!std::cout) throw std::runtime_error("order book output failed");
                }
                std::cerr << "session=" << session << " ended | " << reason << '\n';
            }
        };
        marketcore::run_feed(config, sink);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "marketcore-feed: " << ex.what() << '\n';
        return 1;
    }
}
