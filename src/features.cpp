#include "features.hpp"

namespace marketcore {

FeatureSnapshot calculate_features(const OrderBook& book) {
    FeatureSnapshot sample{book.top(1), FeatureUnavailable::waiting_for_snapshot};
    const auto& view = sample.book;
    if (view.state == BookState::waiting_for_snapshot) return sample;
    if (view.state == BookState::stale) {
        sample.result = FeatureUnavailable::stale_book;
    } else if (view.bids.empty() && view.asks.empty()) {
        sample.result = FeatureUnavailable::empty_book;
    } else if (view.bids.empty()) {
        sample.result = FeatureUnavailable::missing_bid;
    } else if (view.asks.empty()) {
        sample.result = FeatureUnavailable::missing_ask;
    } else {
        const auto& bid = view.bids.front();
        const auto& ask = view.asks.front();
        if (bid.price_ticks > ask.price_ticks) {
            sample.result = FeatureUnavailable::crossed_book;
            return sample;
        }

        // Each operand is a positive int64. Their sum fits uint64, even at the limits.
        const auto mid_half_ticks = static_cast<std::uint64_t>(bid.price_ticks) + static_cast<std::uint64_t>(ask.price_ticks);
        const auto total_size = static_cast<std::uint64_t>(bid.quantity_units) + static_cast<std::uint64_t>(ask.quantity_units);
        const auto size_difference = bid.quantity_units - ask.quantity_units;
        sample.result = FeatureValues{
            ask.price_ticks - bid.price_ticks, mid_half_ticks,
            static_cast<double>(size_difference) / static_cast<double>(total_size)
        };
    }
    return sample;
}

} // namespace marketcore
