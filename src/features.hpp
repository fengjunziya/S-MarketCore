#pragma once

#include "order_book.hpp"

#include <variant>

namespace marketcore {

struct FeatureValues {
    std::int64_t spread_ticks;
    std::uint64_t mid_half_ticks; // Count of half price increments.
    double imbalance;
};

enum class FeatureUnavailable { waiting_for_snapshot, stale_book, empty_book, missing_bid, missing_ask, crossed_book };

struct FeatureSnapshot {
    BookView book; // Owns this event's metadata and at most one quote on each side.
    std::variant<FeatureValues, FeatureUnavailable> result;
};

FeatureSnapshot calculate_features(const OrderBook& book);
std::string features_json(const FeatureSnapshot& snapshot, std::string_view end_reason = {});

} // namespace marketcore
