#include "order_book.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {
using namespace marketcore;
using enum BookSide;
using enum MessageType;

const ProductIncrements grid{DecimalIncrement{"0.01"}, DecimalIncrement{"0.00000001"}};

void check(bool ok, const char* expectation) {
    if (!ok) throw std::runtime_error(expectation);
}

MarketMessage event(MessageType type, std::uint64_t session, std::uint64_t index,
                    std::vector<DepthLevel> levels) {
    NormalizedDepth depth{"BTC-USD", grid, 123456789, std::nullopt, std::move(levels)};
    return {type, session, index, 123456, {}, std::move(depth)};
}

void reads_and_batches() {
    OrderBook book("BTC-USD", grid);
    check(book.top().state == BookState::waiting_for_snapshot && !book.best(bid), "empty at startup");
    std::vector<DepthLevel> levels;
    for (int i = 0; i < 12; ++i) {
        levels.push_back({bid, 89 + i, 30 + i});
        levels.push_back({ask, 212 - i, 40 + i});
    }
    check(book.apply(event(snapshot, 1, 2, std::move(levels))), "initial snapshot");
    const auto before = book.top();
    check(before.bid_count == 12 && before.ask_count == 12, "all levels are stored");
    check(before.bids.size() == 10 && before.asks.size() == 10, "default visible depth");
    check(before.bids.front().price_ticks == 100 && before.bids.back().price_ticks == 91, "bids descending");
    check(before.asks.front().price_ticks == 201 && before.asks.back().price_ticks == 210, "asks ascending");
    check(book.top(0).bids.empty() && book.top(20).asks.size() == 12, "query limit");

    check(book.apply(event(update, 1, 5, {{bid, 100, 0}, {ask, 201, 0}, {bid, 99, 8},
                                          {bid, 99, 85}, {ask, 999, 0}})), "absolute update batch");
    const auto after = book.top();
    check(after.bid_count == 11 && after.ask_count == 11, "missing level deletion is harmless");
    check(book.best(bid)->price_ticks == 99 && book.best(bid)->quantity_units == 85, "last absolute size wins");
    check(book.best(ask)->price_ticks == 202, "former ask two is best");
    check(after.bids.back().price_ticks == 90 && after.asks.back().price_ticks == 211, "former level eleven is visible");
    check(after.position->receive_index == 5 && after.position->exchange_time_ns == 123456789, "batch position");
    check(after.position->received_us == 123456 && !after.position->exchange_sequence, "source metadata");
    check(before.bids[0].price_ticks == 100 && before.position->receive_index == 2, "previous view is independent");

    book.apply(event(update, 1, 6, {{bid, 101, 22}, {bid, 101, 0}, {bid, 101, 12}, {ask, 201, 6}}));
    check(book.best(bid)->price_ticks == 101 && book.best(bid)->quantity_units == 12, "delete and reinsert");
    check(!book.apply(event(update, 1, 6, {{bid, 101, 20}})), "duplicate local index");
    check(!book.apply(event(snapshot, 1, 3, {})) && book.best(bid)->quantity_units == 12, "late snapshot");
    book.apply(event(snapshot, 1, 8, {{ask, 400, 2}, {ask, 401, 1}, {ask, 401, 0}}));
    check(!book.best(bid) && book.best(ask)->price_ticks == 400 && book.top().ask_count == 1, "snapshot replaces both sides");
    book.apply(event(update, 1, 9, {{ask, 400, 0}}));
    check(!book.best(ask) && book.top().state == BookState::live, "empty synchronized book");
}

void lifetime_and_validation() {
    OrderBook book("BTC-USD", grid);
    check(!book.apply(event(update, 1, 1, {{bid, 1, 9}})), "update before snapshot");
    book.apply(event(snapshot, 1, 2, {{bid, 100, 3}, {ask, 101, 4}}));
    auto foreign = event(snapshot, 10, 1, {});
    foreign.depth->product = "ETH-USD";
    check(!book.apply(foreign) && book.top().session == 1, "foreign product");

    const auto rejected = [&](const MarketMessage& bad) {
        try {
            book.apply(bad);
        } catch (const std::invalid_argument&) {
            const auto view = book.top();
            check(view.position->receive_index == 2 && view.bid_count == 1 && view.ask_count == 1, "no partial batch");
            check(book.best(bid)->quantity_units == 3 && book.best(ask)->quantity_units == 4, "prior quotes intact");
            return;
        }
        throw std::runtime_error("expected incompatible depth to be rejected");
    };
    rejected(event(update, 1, 3, {{bid, 100, 9}, {ask, 101, -1}}));
    rejected(event(snapshot, 1, 3, {{bid, 80, 8}, {ask, 0, 5}}));
    auto wrong_grid = event(update, 1, 3, {{bid, 100, 9}});
    wrong_grid.depth->increments.price = DecimalIncrement{"0.05"};
    rejected(wrong_grid);
    wrong_grid.depth->increments.price = DecimalIncrement{"0.01000"};
    check(book.apply(wrong_grid), "equivalent grid spellings");

    check(book.end_session(1), "first disconnect");
    const auto stale = book.top();
    check(stale.state == BookState::stale && !stale.position && stale.bids.empty() && stale.asks.empty(), "invalidate on close");
    check(!book.end_session(1) && !book.apply(event(snapshot, 1, 99, {})), "closed session cannot revive");
    book.apply(event(snapshot, 2, 1, {{ask, 200, 12}}));
    check(!book.end_session(1) && !book.apply(event(update, 1, 100, {{bid, 11, 2}})), "late notifications from old session");
    check(!book.best(bid) && book.best(ask)->price_ticks == 200, "fresh one-sided snapshot");
    check(!book.apply(event(update, 3, 2, {{bid, 50, 2}})), "new session cannot update old book");
    check(book.top().state == BookState::waiting_for_snapshot && !book.best(ask), "old price hidden while waiting");
    check(book.apply(event(snapshot, 3, 3, {})) && book.top().state == BookState::live, "empty snapshot is valid");
}

void display_units() {
    DecimalIncrement nickel{"0.0500"};
    check(nickel.amount(22) == "1.10" && nickel.amount(0) == "0.00", "non-power-of-ten formatting");
    check(grid.quantity.amount(1) == "0.00000001", "smallest quantity");
    const auto max = std::numeric_limits<std::int64_t>::max();
    check(grid.price.amount(max) == "92233720368547758.07", "maximum tick count");
    DecimalIncrement large{"9223372036854775807"};
    check(large.units(large.amount(max)) == max, "wide multiplication round-trip");
}
} // namespace

int main() {
    try {
        reads_and_batches();
        lifetime_and_validation();
        display_units();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
