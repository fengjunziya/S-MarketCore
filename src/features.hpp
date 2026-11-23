#pragma once

#include "order_book.hpp"

#include <boost/json/fwd.hpp>
#include <variant>

namespace marketcore {

struct FeatureValues {
    std::int64_t spread_ticks;
    std::uint64_t mid_half_ticks; // Count of half price increments.
    double imbalance;
    bool operator==(const FeatureValues&) const = default;
};

enum class FeatureUnavailable { waiting_for_snapshot, stale_book, empty_book, missing_bid, missing_ask, crossed_book };
using FeatureResult = std::variant<FeatureValues, FeatureUnavailable>;

struct FeatureSnapshot {
    BookView book; // Owns this event's metadata and at most one quote on each side.
    FeatureResult result;
};

FeatureSnapshot calculate_features(const OrderBook& book);
FeatureResult calculate_feature_values(const BookView& view);
boost::json::object monitor_book_fields(const BookView& view);
std::string features_json(const FeatureSnapshot& snapshot, std::string_view end_reason = {});

} // namespace marketcore
