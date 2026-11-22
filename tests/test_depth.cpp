#include "coinbase.hpp"

#include <boost/json.hpp>

#include <iostream>
#include <limits>

namespace {
using namespace marketcore;
namespace json = boost::json;

void check(bool ok, const char* expectation) {
    if (!ok) throw std::runtime_error(expectation);
}

template<typename F>
void rejects(F operation, std::string_view context) {
    try {
        operation();
    } catch (const std::runtime_error& error) {
        if (std::string_view{error.what()}.find(context) != std::string_view::npos) return;
        throw;
    }
    throw std::runtime_error("expected rejection: " + std::string(context));
}

void decimal_units() {
    DecimalIncrement nickel{"0.0500"};
    check(nickel.units("001.100000") == 22, "non-power-of-ten price step");
    check(nickel.units("461168601842738790.35") == std::numeric_limits<std::int64_t>::max(), "int64 maximum in ticks");
    rejects([&] { nickel.units("461168601842738790.40"); }, "exceeds int64");
    rejects([&] { nickel.units("1.01"); }, "off the increment");
    rejects([&] { nickel.units("1.001"); }, "finer");
    check(DecimalIncrement{"0.01"}.units("90071992547409.93") == 9007199254740993LL, "exact beyond binary64");
    check(DecimalIncrement{"0.00000001"}.units("0.0000000100") == 1, "one satoshi");
    check(DecimalIncrement{"5"}.units("15.00") == 3, "whole-number increment");
    for (auto text : {"-1", "+1", "1e2", ".1", "1.", "1.2.3", " 1", "NaN", ""}) {
        rejects([&] { nickel.units(text); }, "");
    }
    for (auto step : {"0", "-0.01", "0.0000000000000000001", "99999999999999999999999999999999999999999999"}) {
        rejects([&] { DecimalIncrement invalid{step}; }, "");
    }
}

void batches_and_metadata() {
    const std::string product = "BTC-USD";
    std::vector<MarketMessage> received;
    const FeedSink sink{[&](const MarketMessage& m) { received.push_back(m); }, {}};
    Subscription sub(product, 7, sink, coinbase_increments(product));
    const std::string snapshot = R"({"type":"snapshot","product_id":"BTC-USD","bids":[["10101.80000","0.162567"]],"asks":[["10102.55","0.00000001"]]})";
    sub.receive(snapshot, 11, 2345000);
    sub.receive(R"({"type":"l2update","product_id":"BTC-USD","time":"1970-01-01T01:30:00.123456789+01:30","sequence":18446744073709551615,"changes":[["sell","10102.55","0"],["buy","10101.8","1"],["buy","10101.80","0.25"]]})", 12, 2345001);
    check(received.empty() && !sub.ready(), "withhold both batches until confirmation");
    sub.receive(R"({"type":"subscriptions","channels":[{"name":"heartbeat","product_ids":["BTC-USD"]},{"name":"level2_50","product_ids":["BTC-USD"]}]})", 13, 2345002);
    check(received.size() == 2 && sub.ready(), "one callback per batch");
    const auto& first = received.front();
    check(first.type == MessageType::snapshot && first.raw == snapshot, "retain source message");
    check(first.session == 7 && first.receive_index == 11 && first.received_us == 2345000, "retain original receive metadata");
    const auto& book = first.depth.value();
    check(book.product == product && !book.exchange_time_ns && !book.exchange_sequence, "absent source metadata");
    check(book.levels.size() == 2 && book.levels[0].side == BookSide::bid && book.levels[1].side == BookSide::ask, "snapshot sides");
    check(book.levels[0].price_ticks == 1010180 && book.levels[0].quantity_units == 16256700, "snapshot numeric conversion");
    check(book.levels[1].quantity_units == 1, "minimum quantity");
    const auto& last = received.back();
    const auto& batch = last.depth.value();
    check(last.type == MessageType::update && last.receive_index == 12 && batch.levels.size() == 3, "retain update boundary");
    check(batch.exchange_time_ns == 123456789 && batch.exchange_sequence == std::numeric_limits<std::uint64_t>::max(), "source timestamp and sequence");
    check(batch.levels[0].side == BookSide::ask && batch.levels[0].quantity_units == 0, "zero deletion");
    check(batch.levels[1].price_ticks == batch.levels[2].price_ticks && batch.levels[1].quantity_units == 100000000
          && batch.levels[2].quantity_units == 25000000, "repeated prices retain order and absolute sizes");
    const auto out = json::parse(normalized_json(last)).as_object();
    check(out.at("quantity_increment").as_string() == "0.00000001" && out.at("levels").as_array().size() == 3, "self-describing JSON");
}

void time_and_invalid_input() {
    const auto rules = coinbase_increments("BTC-USD").value();
    json::object update{{"changes", json::array{}}};
    const auto parse = [&] { return normalize_depth(update, MessageType::update, "BTC-USD", rules); };
    const auto at = [&](const char* value) { update["time"] = value; return parse().exchange_time_ns.value(); };
    check(at("1969-12-31T23:59:59.999999999Z") == -1, "nanosecond before epoch");
    check(at("2024-02-29T00:00:00Z") == at("2024-02-28T19:00:00-05:00"), "leap day and time zone");
    check(at("1677-09-21T00:12:43.145224192Z") == std::numeric_limits<std::int64_t>::min(), "minimum timestamp");
    check(at("2262-04-11T23:47:16.8547758070Z") == std::numeric_limits<std::int64_t>::max(), "maximum timestamp");
    for (auto invalid : {"2023-02-29T00:00:00Z", "2024-01-01T00:00:00", "2024-01-01T00:00:00+24:00",
                         "2024-01-01T00:00:00.0000000001Z", "2262-04-11T23:47:16.854775808Z"}) {
        rejects([&] { at(invalid); }, "");
    }
    update.erase("time");
    update["sequence"] = -1;
    rejects(parse, "exchange sequence");
    update.erase("sequence");
    for (auto row : {R"(["BUY","100","1"])", R"(["sell",100,"1"])", R"(["buy","0","1"])",
                     R"(["sell","1","-0.1"])", R"(["sell","1","0.000000001"])", R"(["buy","1"])", R"(null)"}) {
        update["changes"] = json::parse(std::string("[[\"buy\",\"10\",\"1\"],") + row + "]");
        rejects(parse, "changes[1]");
    }
    json::object empty{{"bids", json::array{}}, {"asks", json::array{}}};
    check(normalize_depth(empty, MessageType::snapshot, "BTC-USD", rules).levels.empty(), "empty snapshot");
    empty["asks"] = "wrong type";
    rejects([&] { normalize_depth(empty, MessageType::snapshot, "BTC-USD", rules); }, "asks");
}
} // namespace

int main() {
    try {
        decimal_units();
        batches_and_metadata();
        time_and_invalid_input();
        std::cout << "Decimal units, ordered depth batches, metadata and invalid inputs passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
