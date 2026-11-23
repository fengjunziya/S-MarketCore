#include "features.hpp"

#include <utility>

namespace marketcore {

FeatureSnapshot calculate_features(const OrderBook& book) {
    auto view = book.top(1);
    auto result = calculate_feature_values(view);
    return {std::move(view), result};
}

FeatureResult calculate_feature_values(const BookView& view) {
    if (view.state == BookState::waiting_for_snapshot) return FeatureUnavailable::waiting_for_snapshot;
    if (view.state == BookState::stale) return FeatureUnavailable::stale_book;
    if (view.bids.empty() && view.asks.empty()) return FeatureUnavailable::empty_book;
    if (view.bids.empty()) return FeatureUnavailable::missing_bid;
    if (view.asks.empty()) return FeatureUnavailable::missing_ask;
    const auto& bid = view.bids.front();
    const auto& ask = view.asks.front();
    if (bid.price_ticks > ask.price_ticks) return FeatureUnavailable::crossed_book;

    // Each operand is a positive int64. Their sum fits uint64, even at the limits.
    const auto mid_half_ticks = static_cast<std::uint64_t>(bid.price_ticks) + static_cast<std::uint64_t>(ask.price_ticks);
    const auto total_size = static_cast<std::uint64_t>(bid.quantity_units) + static_cast<std::uint64_t>(ask.quantity_units);
    const auto size_difference = bid.quantity_units - ask.quantity_units;
    return FeatureValues{ask.price_ticks - bid.price_ticks, mid_half_ticks,
                         static_cast<double>(size_difference) / static_cast<double>(total_size)};
}

} // namespace marketcore
