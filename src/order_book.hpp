#pragma once

#include "feed.hpp"

#include <cstddef>
#include <map>

namespace marketcore {

enum class BookState { waiting_for_snapshot, live, stale };

struct BookPosition {
    MessageType type;
    std::uint64_t receive_index;
    std::int64_t received_us;
    std::optional<std::int64_t> exchange_time_ns;
    std::optional<std::uint64_t> exchange_sequence;
};

struct BookView {
    std::string product;
    ProductIncrements increments;
    BookState state;
    std::uint64_t session;
    std::optional<BookPosition> position;
    std::size_t bid_count, ask_count; // Full nonzero depth, before limiting the view.
    std::vector<DepthLevel> bids, asks;
};

// Owned by one event loop. A view owns its data and survives subsequent updates.
class OrderBook {
public:
    OrderBook(std::string product, ProductIncrements increments);
    void begin_session(std::uint64_t session);
    bool apply(const MarketMessage& message); // True when a complete batch was applied.
    bool end_session(std::uint64_t session);
    std::optional<DepthLevel> best(BookSide side) const;
    BookView top(std::size_t limit = 10) const;

private:
    using Levels = std::map<std::int64_t, std::int64_t>;
    static void commit_changes(Levels& levels, Levels& changes);
    void reset(std::uint64_t session, BookState state);

    std::string product_;
    ProductIncrements increments_;
    std::uint64_t session_ = 0;
    BookState state_ = BookState::waiting_for_snapshot;
    std::optional<BookPosition> position_;
    Levels bids_, asks_;
};

std::string book_json(const BookView& view, std::string_view end_reason = {});

} // namespace marketcore
