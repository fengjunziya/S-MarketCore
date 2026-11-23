#include "features.hpp"

#include <boost/json.hpp>

#include <stdexcept>

namespace marketcore {
namespace json = boost::json;
namespace {

const char* state_name(BookState state) {
    switch (state) {
        case BookState::waiting_for_snapshot: return "waiting_for_snapshot";
        case BookState::live: return "live";
        case BookState::stale: return "stale";
    }
    throw std::logic_error("unknown book state");
}

json::object event_fields(const BookView& view, std::string_view end_reason) {
    json::object out;
    out["state"] = state_name(view.state);
    out["product"] = view.product;
    out["session"] = view.session;
    if (view.position) {
        const auto& pos = *view.position;
        out["type"] = pos.type == MessageType::snapshot ? "snapshot" : "update";
        out["receive_index"] = pos.receive_index;
        out["received_us"] = pos.received_us;
        out["exchange_time_ns"] = pos.exchange_time_ns ? json::value(*pos.exchange_time_ns) : json::value(nullptr);
        out["exchange_sequence"] = pos.exchange_sequence ? json::value(*pos.exchange_sequence) : json::value(nullptr);
    } else {
        out["type"] = view.state == BookState::stale ? "session_end" : "waiting";
        if (!end_reason.empty()) out["reason"] = end_reason;
    }
    out["price_increment"] = view.increments.price.text();
    out["quantity_increment"] = view.increments.quantity.text();
    return out;
}

json::object quote_fields(const DepthLevel& level, const ProductIncrements& increments) {
    return {{"price", increments.price.amount(level.price_ticks)},
            {"quantity", increments.quantity.amount(level.quantity_units)},
            {"price_ticks", level.price_ticks}, {"quantity_units", level.quantity_units}};
}

const char* reason_code(FeatureUnavailable reason) {
    switch (reason) {
        case FeatureUnavailable::waiting_for_snapshot: return "waiting_for_snapshot";
        case FeatureUnavailable::stale_book: return "stale_book";
        case FeatureUnavailable::empty_book: return "empty_book";
        case FeatureUnavailable::missing_bid: return "missing_bid";
        case FeatureUnavailable::missing_ask: return "missing_ask";
        case FeatureUnavailable::crossed_book: return "crossed_book";
    }
    throw std::logic_error("unknown feature availability reason");
}

void add_depth(json::object& out, const BookView& view) {
    out["bid_count"] = view.bid_count;
    out["ask_count"] = view.ask_count;
    const auto quotes = [&](const auto& levels) {
        json::array rows;
        rows.reserve(levels.size());
        for (const auto& level : levels) rows.push_back(quote_fields(level, view.increments));
        return rows;
    };
    out["bids"] = quotes(view.bids);
    out["asks"] = quotes(view.asks);
}

void add_features(json::object& out, const BookView& view, const FeatureResult& result) {
    if (const auto* values = std::get_if<FeatureValues>(&result)) {
        out["available"] = true;
        out["unavailable_reason"] = nullptr;
        out["spread"] = view.increments.price.amount(values->spread_ticks);
        out["mid_price"] = view.increments.price.amount_from_half_units(values->mid_half_ticks);
        out["imbalance"] = values->imbalance;
    } else {
        out["available"] = false;
        out["unavailable_reason"] = reason_code(std::get<FeatureUnavailable>(result));
        out["spread"] = nullptr;
        out["mid_price"] = nullptr;
        out["imbalance"] = nullptr;
    }
}

} // namespace

std::string book_json(const BookView& view, std::string_view end_reason) {
    auto out = event_fields(view, end_reason);
    add_depth(out, view);
    return json::serialize(out);
}

std::string features_json(const FeatureSnapshot& snapshot, std::string_view end_reason) {
    const auto& view = snapshot.book;
    auto out = event_fields(view, end_reason);
    if (!view.position) {
        out["receive_index"] = nullptr;
        out["received_us"] = nullptr;
        out["exchange_time_ns"] = nullptr;
        out["exchange_sequence"] = nullptr;
    }
    const auto best = [&](const auto& side) -> json::value {
        if (side.empty()) return nullptr;
        return quote_fields(side.front(), view.increments);
    };
    out["best_bid"] = best(view.bids);
    out["best_ask"] = best(view.asks);
    add_features(out, view, snapshot.result);
    return json::serialize(out);
}

json::object monitor_book_fields(const BookView& view) {
    json::object out{{"product", view.product}, {"session", view.session}, {"book_state", state_name(view.state)}};
    out["price_increment"] = view.increments.price.text();
    out["quantity_increment"] = view.increments.quantity.text();
    out["book_receive_index"] = view.position ? json::value(view.position->receive_index) : json::value(nullptr);
    out["book_received_us"] = view.position ? json::value(view.position->received_us) : json::value(nullptr);
    add_depth(out, view);
    add_features(out, view, calculate_feature_values(view));
    return out;
}

} // namespace marketcore
