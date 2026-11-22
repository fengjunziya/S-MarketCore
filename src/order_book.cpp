#include "order_book.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace marketcore {
namespace json = boost::json;

OrderBook::OrderBook(std::string product, ProductIncrements increments)
    : product_(std::move(product)), increments_(std::move(increments)) {}

void OrderBook::reset(std::uint64_t session, BookState state) {
    bids_.clear();
    asks_.clear();
    position_.reset();
    session_ = session;
    state_ = state;
}

bool OrderBook::end_session(std::uint64_t session) {
    if (session < session_ || (session == session_ && state_ == BookState::stale)) return false;
    reset(session, BookState::stale);
    return true;
}

void OrderBook::commit_changes(Levels& levels, Levels& changes) {
    // All nodes are allocated during staging. Both maps use the same allocator.
    while (!changes.empty()) {
        auto node = changes.extract(changes.begin());
        if (node.mapped() == 0) {
            levels.erase(node.key());
        } else {
            auto result = levels.insert(std::move(node));
            if (!result.inserted) result.position->second = result.node.mapped();
        }
    }
}

bool OrderBook::apply(const MarketMessage& message) {
    if (message.session < session_ || (message.session == session_ && state_ == BookState::stale)) return false;
    if (!message.depth) throw std::invalid_argument("order book requires normalized depth");
    const auto& depth = *message.depth;
    if (depth.product != product_) return false;
    if (message.session > session_) reset(message.session, BookState::waiting_for_snapshot);
    if (position_ && message.receive_index <= position_->receive_index) return false;

    const bool snapshot = message.type == MessageType::snapshot;
    if (!snapshot && state_ != BookState::live) return false;
    if (depth.increments != increments_) throw std::invalid_argument("order book increments do not match");

    Levels bid_changes, ask_changes;
    for (const auto& [side, price, quantity] : depth.levels) {
        if ((side != BookSide::bid && side != BookSide::ask) || price <= 0 || quantity < 0) {
            throw std::invalid_argument("invalid normalized book level");
        }
        auto& changes = side == BookSide::bid ? bid_changes : ask_changes;
        if (snapshot && quantity == 0) changes.erase(price);
        else changes.insert_or_assign(price, quantity);
    }
    if (snapshot) {
        bids_.swap(bid_changes);
        asks_.swap(ask_changes);
    } else {
        commit_changes(bids_, bid_changes);
        commit_changes(asks_, ask_changes);
    }
    position_ = BookPosition{message.type, message.receive_index, message.received_us,
                             depth.exchange_time_ns, depth.exchange_sequence};
    state_ = BookState::live;
    return true;
}

std::optional<DepthLevel> OrderBook::best(BookSide side) const {
    if (side == BookSide::bid && !bids_.empty()) {
        const auto& [price, quantity] = *bids_.rbegin();
        return DepthLevel{side, price, quantity};
    }
    if (side == BookSide::ask && !asks_.empty()) {
        const auto& [price, quantity] = *asks_.begin();
        return DepthLevel{side, price, quantity};
    }
    return std::nullopt;
}

BookView OrderBook::top(std::size_t limit) const {
    BookView view{product_, increments_, state_, session_, position_, bids_.size(), asks_.size(), {}, {}};
    const auto append = [](auto& out, BookSide side, auto first, std::size_t count) {
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i, ++first) {
            out.push_back({side, first->first, first->second});
        }
    };
    append(view.bids, BookSide::bid, bids_.rbegin(), std::min(limit, bids_.size()));
    append(view.asks, BookSide::ask, asks_.begin(), std::min(limit, asks_.size()));
    return view;
}

std::string book_json(const BookView& view, std::string_view end_reason) {
    json::object out;
    switch (view.state) {
        case BookState::waiting_for_snapshot: out["state"] = "waiting_for_snapshot"; break;
        case BookState::live: out["state"] = "live"; break;
        case BookState::stale: out["state"] = "stale"; break;
    }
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
    out["bid_count"] = view.bid_count;
    out["ask_count"] = view.ask_count;
    const auto quotes = [&](const auto& levels) {
        json::array rows;
        rows.reserve(levels.size());
        for (const auto& level : levels) {
            rows.push_back({{"price", view.increments.price.amount(level.price_ticks)},
                            {"quantity", view.increments.quantity.amount(level.quantity_units)},
                            {"price_ticks", level.price_ticks}, {"quantity_units", level.quantity_units}});
        }
        return rows;
    };
    out["bids"] = quotes(view.bids);
    out["asks"] = quotes(view.asks);
    return json::serialize(out);
}

} // namespace marketcore
