#include "order_book.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace marketcore {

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

void OrderBook::begin_session(std::uint64_t session) {
    if (session > session_) reset(session, BookState::waiting_for_snapshot);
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
    begin_session(message.session);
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

} // namespace marketcore
