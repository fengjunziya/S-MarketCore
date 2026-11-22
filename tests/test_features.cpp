#include "features.hpp"

#include <boost/json.hpp>

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {
using namespace marketcore;
using enum BookSide;
using enum MessageType;
namespace json = boost::json;

const ProductIncrements grid{DecimalIncrement{"0.01"}, DecimalIncrement{"0.00000001"}};

void check(bool ok, const char* expectation) {
    if (!ok) throw std::runtime_error(expectation);
}

MarketMessage message(MessageType type, std::uint64_t session, std::uint64_t index,
                      std::vector<DepthLevel> levels, const ProductIncrements& increments = grid) {
    NormalizedDepth depth{"BTC-USD", increments, 123456789, std::nullopt, std::move(levels)};
    return {type, session, index, 123456, {}, std::move(depth)};
}

json::object output(const FeatureSnapshot& frame, std::string_view end_reason = {}) {
    return json::parse(features_json(frame, end_reason)).as_object();
}

void expect_unavailable(const FeatureSnapshot& sample, FeatureUnavailable reason, const char* code) {
    check(std::get<FeatureUnavailable>(sample.result) == reason, "typed unavailability reason");
    const auto row = output(sample);
    check(!row.at("available").as_bool() && row.at("unavailable_reason").as_string() == code, "JSON unavailability reason");
    check(row.at("spread").is_null() && row.at("mid_price").is_null() && row.at("imbalance").is_null(), "no stale values");
}

void three_events() {
    OrderBook book("BTC-USD", grid);
    book.apply(message(snapshot, 1, 2, {{bid, 9999, 120}, {bid, 9998, 200}, {ask, 10001, 80}}));
    const auto initial = calculate_features(book);
    const auto& first = std::get<FeatureValues>(initial.result);
    check(first.spread_ticks == 2 && first.mid_half_ticks == 20000 && first.imbalance == 0.2, "initial factors");
    check(initial.book.bids.size() == 1 && initial.book.asks.size() == 1, "only inside quotes needed");
    const auto row = output(initial);
    check(row.at("spread").as_string() == "0.02" && row.at("mid_price").as_string() == "100.00", "exact quote currency");
    check(row.at("receive_index").as_int64() == 2 && row.at("exchange_time_ns").as_int64() == 123456789, "snapshot position");

    book.apply(message(update, 1, 4, {{bid, 9999, 1}, {bid, 9999, 60}}));
    const auto changed = calculate_features(book);
    const auto& second = std::get<FeatureValues>(changed.result);
    check(second.spread_ticks == 2 && second.mid_half_ticks == 20000 && second.imbalance == -1.0 / 7, "size-only update");
    check(initial.book.bids.front().quantity_units == 120 && changed.book.bids.front().quantity_units == 60, "independent feature snapshots");

    book.apply(message(update, 1, 5, {{bid, 9999, 0}}));
    const auto promoted = calculate_features(book);
    const auto& third = std::get<FeatureValues>(promoted.result);
    check(third.spread_ticks == 3 && third.mid_half_ticks == 19999 && third.imbalance == 3.0 / 7, "new best bid");
    check(output(promoted).at("mid_price").as_string() == "99.995", "half-cent midpoint");
}

void validity_and_recovery() {
    OrderBook book("BTC-USD", grid);
    expect_unavailable(calculate_features(book), FeatureUnavailable::waiting_for_snapshot, "waiting_for_snapshot");
    book.apply(message(snapshot, 1, 1, {}));
    expect_unavailable(calculate_features(book), FeatureUnavailable::empty_book, "empty_book");
    book.apply(message(update, 1, 2, {{bid, 100, 5}}));
    expect_unavailable(calculate_features(book), FeatureUnavailable::missing_ask, "missing_ask");
    book.apply(message(update, 1, 3, {{bid, 100, 0}, {ask, 101, 5}}));
    expect_unavailable(calculate_features(book), FeatureUnavailable::missing_bid, "missing_bid");
    book.apply(message(update, 1, 4, {{bid, 102, 5}}));
    expect_unavailable(calculate_features(book), FeatureUnavailable::crossed_book, "crossed_book");
    book.apply(message(update, 1, 5, {{bid, 102, 0}, {bid, 101, 5}}));
    const auto locked = output(calculate_features(book));
    check(locked.at("available").as_bool() && locked.at("spread").as_string() == "0.00", "locked quote has zero spread");
    check(locked.at("mid_price").as_string() == "1.01" && locked.at("imbalance").to_number<double>() == 0.0, "locked quote factors");

    book.end_session(1);
    const auto ended = calculate_features(book);
    expect_unavailable(ended, FeatureUnavailable::stale_book, "stale_book");
    const auto end_row = output(ended, "test disconnect");
    check(end_row.at("type").as_string() == "session_end" && end_row.at("reason").as_string() == "test disconnect", "end cause");
    check(end_row.at("receive_index").is_null() && end_row.at("best_bid").is_null() && end_row.at("best_ask").is_null(), "invalidate quotes");
    book.apply(message(snapshot, 2, 2, {{bid, 200, 1}, {ask, 204, 3}}));
    const auto recovered = calculate_features(book);
    check(recovered.book.session == 2 && std::get<FeatureValues>(recovered.result).imbalance == -0.5, "new session, fresh features");
}

FeatureSnapshot two_quotes(const char* price_step, std::int64_t bid_price, std::int64_t ask_price,
                           std::int64_t bid_size, std::int64_t ask_size) {
    const ProductIncrements steps{DecimalIncrement{price_step}, DecimalIncrement{"1"}};
    OrderBook book("BTC-USD", steps);
    book.apply(message(snapshot, 1, 1, {{bid, bid_price, bid_size}, {ask, ask_price, ask_size}}, steps));
    return calculate_features(book);
}

void arithmetic_limits() {
    const auto high = std::numeric_limits<std::int64_t>::max();
    const auto almost_equal = two_quotes("1", high - 1, high, high, high - 1);
    const auto& values = std::get<FeatureValues>(almost_equal.result);
    check(values.mid_half_ticks == std::numeric_limits<std::uint64_t>::max() - 2, "unsigned sum of price ticks");
    check(output(almost_equal).at("mid_price").as_string() == "9223372036854775806.5", "large midpoint");
    check(values.imbalance == std::ldexp(1.0, -64), "one quantity unit remains visible near int64 max");
    const auto reversed = two_quotes("1", 1, high, high - 1, high);
    const auto& negative = std::get<FeatureValues>(reversed.result);
    check(negative.spread_ticks == high - 1 && negative.imbalance == -values.imbalance, "large spread and negative imbalance");
    check(output(two_quotes("0.05", 2001, 2002, 1, 1)).at("mid_price").as_string() == "100.075", "nickel tick midpoint");
    check(output(two_quotes("0.02", 49, 50, 1, 1)).at("mid_price").as_string() == "0.99", "even increment coefficient");
    check(output(two_quotes("0.000000000000000001", 1, 2, 1, 1)).at("mid_price").as_string() == "0.0000000000000000015",
          "half the smallest supported decimal increment");
    const auto huge_grid = two_quotes("9223372036854775807", high, high, 1, 1);
    check(output(huge_grid).at("mid_price").as_string() == huge_grid.book.increments.price.amount(high), "wide price coefficient product");
}
} // namespace

int main() {
    try {
        three_events();
        validity_and_recovery();
        arithmetic_limits();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
