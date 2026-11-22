#include "coinbase.hpp"

#include <boost/json.hpp>
#include <boost/multiprecision/cpp_int.hpp>

#include <chrono>
#include <limits>

namespace marketcore {
namespace json = boost::json;
namespace {
using Wide = boost::multiprecision::checked_uint128_t;
constexpr auto max_units = std::numeric_limits<std::int64_t>::max();

std::string decimal_text(const Wide& scaled, unsigned places) {
    auto digits = scaled.str();
    if (places > 0) {
        if (digits.size() <= places) digits.insert(0, places + 1 - digits.size(), '0');
        digits.insert(digits.size() - places, 1, '.');
    }
    return digits;
}

struct DecimalParts {
    std::string_view whole;
    std::string_view fraction;
};

DecimalParts split_decimal(std::string_view text) {
    const auto dot = text.find('.');
    auto whole = text.substr(0, dot);
    auto fraction = dot == text.npos ? std::string_view{} : text.substr(dot + 1);
    if (whole.empty() || (dot != text.npos && fraction.empty())) {
        throw std::runtime_error("expected an unsigned decimal");
    }
    while (fraction.ends_with('0')) fraction.remove_suffix(1);
    return {whole, fraction};
}

Wide scaled_integer(DecimalParts parts, unsigned places) {
    if (parts.fraction.size() > places) throw std::runtime_error("fraction is finer than the increment");
    Wide result = 0;
    for (auto digits : {parts.whole, parts.fraction}) {
        for (char c : digits) {
            if (c < '0' || c > '9') throw std::runtime_error("expected decimal digits");
            result = result * 10 + (c - '0');
        }
    }
    for (auto i = parts.fraction.size(); i < places; ++i) result *= 10;
    return result;
}

std::string_view text_value(const json::value& value) {
    if (!value.is_string()) throw std::runtime_error("expected a JSON string");
    const auto& text = value.as_string();
    return {text.data(), text.size()};
}

int time_digits(std::string_view digits) {
    int n = 0;
    for (char c : digits) {
        if (c < '0' || c > '9') throw std::runtime_error("invalid digit in exchange time");
        n = n * 10 + (c - '0');
    }
    return n;
}

// RFC 3339 civil time -> UTC Unix nanoseconds, independent of the machine's timezone.
std::int64_t unix_nanoseconds(std::string_view s) {
    using namespace std::chrono;
    if (s.size() < 20 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':') {
        throw std::runtime_error("invalid exchange time format");
    }
    const auto date = year{time_digits(s.substr(0, 4))} / time_digits(s.substr(5, 2)) / time_digits(s.substr(8, 2));
    const int hour = time_digits(s.substr(11, 2));
    const int minute = time_digits(s.substr(14, 2));
    const int second = time_digits(s.substr(17, 2));
    if (!date.ok() || hour > 23 || minute > 59 || second > 59) throw std::runtime_error("invalid exchange date or time");
    s.remove_prefix(19);
    int fraction_ns = 0;
    if (s.starts_with('.')) {
        s.remove_prefix(1);
        const auto end = s.find_first_not_of("0123456789");
        const auto digits = s.substr(0, end);
        if (digits.empty() || (digits.size() > 9 && digits.find_first_not_of('0', 9) != digits.npos)) {
            throw std::runtime_error("invalid nanosecond fraction");
        }
        fraction_ns = time_digits(digits.substr(0, 9));
        for (auto i = digits.size(); i < 9; ++i) fraction_ns *= 10;
        s.remove_prefix(digits.size());
    }
    int offset_minutes = 0;
    if (s != "Z") {
        if (s.size() != 6 || (s[0] != '+' && s[0] != '-') || s[3] != ':') throw std::runtime_error("invalid UTC offset");
        const int h = time_digits(s.substr(1, 2)), m = time_digits(s.substr(4, 2));
        if (h > 23 || m > 59) throw std::runtime_error("invalid UTC offset");
        offset_minutes = (s[0] == '+' ? 1 : -1) * (h * 60 + m);
    }
    const auto instant = sys_days{date} + hours{hour} + minutes{minute - offset_minutes} + seconds{second};
    using boost::multiprecision::int128_t;
    const int128_t ns = int128_t{instant.time_since_epoch().count()} * 1'000'000'000 + fraction_ns;
    if (ns < std::numeric_limits<std::int64_t>::min() || ns > max_units) throw std::runtime_error("exchange time outside int64 nanoseconds");
    return static_cast<std::int64_t>(ns);
}

BookSide update_side(const json::value& value) {
    const auto side = text_value(value);
    if (side == "buy") return BookSide::bid;
    if (side == "sell") return BookSide::ask;
    throw std::runtime_error("expected side buy or sell");
}

std::int64_t level_units(const json::value& value, const DecimalIncrement& step, const char* label) {
    try {
        return step.units(text_value(value));
    } catch (const std::runtime_error& e) {
        throw std::runtime_error(std::string(label) + " (step " + step.text() + "): " + e.what());
    }
}

void append_levels(NormalizedDepth& depth, const json::object& object, const char* field,
                   std::optional<BookSide> fixed_side) {
    const auto* rows = object.if_contains(field);
    if (!rows || !rows->is_array()) throw std::runtime_error(std::string(field) + " must be an array");
    const auto& array = rows->as_array();
    depth.levels.reserve(depth.levels.size() + array.size());
    for (std::size_t i = 0; i < array.size(); ++i) {
        try {
            const auto* row = array[i].if_array();
            if (!row || row->size() != (fixed_side ? 2u : 3u)) throw std::runtime_error("incorrect level tuple shape");
            const auto side = fixed_side ? *fixed_side : update_side((*row)[0]);
            const auto price = level_units((*row)[row->size() - 2], depth.increments.price, "price");
            if (price == 0) throw std::runtime_error("price must be positive");
            const auto quantity = level_units(row->back(), depth.increments.quantity, "quantity");
            depth.levels.push_back({side, price, quantity});
        } catch (const std::runtime_error& e) {
            throw std::runtime_error(depth.product + " " + field + "[" + std::to_string(i) + "]: " + e.what());
        }
    }
}

} // namespace

DecimalIncrement::DecimalIncrement(std::string_view step) : text_(step) {
    const auto parts = split_decimal(step);
    if (parts.fraction.size() > 18) throw std::runtime_error("increment supports at most 18 fractional places");
    places_ = static_cast<unsigned>(parts.fraction.size());
    const auto value = scaled_integer(parts, places_);
    if (value == 0 || value > max_units) throw std::runtime_error("increment coefficient must be a positive int64");
    coefficient_ = static_cast<std::int64_t>(value);
}

std::int64_t DecimalIncrement::units(std::string_view amount) const {
    const auto numerator = scaled_integer(split_decimal(amount), places_);
    if (numerator % coefficient_ != 0) throw std::runtime_error("value is off the increment grid");
    const auto count = numerator / coefficient_;
    if (count > max_units) throw std::runtime_error("unit count exceeds int64");
    return static_cast<std::int64_t>(count);
}

std::string DecimalIncrement::amount(std::int64_t units) const {
    if (units < 0) throw std::invalid_argument("amount requires nonnegative units");
    return decimal_text(Wide{units} * coefficient_, places_);
}

std::string DecimalIncrement::amount_from_half_units(std::uint64_t half_units) const {
    const Wide scaled_twice = Wide{half_units} * coefficient_;
    auto digits = decimal_text(scaled_twice / 2, places_);
    if (scaled_twice % 2 != 0) {
        if (places_ == 0) digits.push_back('.');
        digits.push_back('5');
    }
    return digits;
}

std::optional<ProductIncrements> coinbase_increments(std::string_view product) {
    if (product == "BTC-USD" || product == "ETH-USD") {
        return ProductIncrements{DecimalIncrement{"0.01"}, DecimalIncrement{"0.00000001"}};
    }
    return std::nullopt;
}

NormalizedDepth normalize_depth(const json::object& object, MessageType type,
                                const std::string& product, const ProductIncrements& increments) {
    NormalizedDepth depth{product, increments, std::nullopt, std::nullopt, {}};
    if (const auto* time = object.if_contains("time"); time && !time->is_null()) {
        depth.exchange_time_ns = unix_nanoseconds(text_value(*time));
    }
    if (const auto* sequence = object.if_contains("sequence"); sequence && !sequence->is_null()) {
        if (sequence->is_uint64()) depth.exchange_sequence = sequence->as_uint64();
        else if (sequence->is_int64() && sequence->as_int64() >= 0) {
            depth.exchange_sequence = static_cast<std::uint64_t>(sequence->as_int64());
        } else {
            throw std::runtime_error("exchange sequence must be a nonnegative integer");
        }
    }
    if (type == MessageType::snapshot) {
        append_levels(depth, object, "bids", BookSide::bid);
        append_levels(depth, object, "asks", BookSide::ask);
    } else {
        append_levels(depth, object, "changes", std::nullopt);
    }
    return depth;
}

std::string normalized_json(const MarketMessage& message) {
    const auto& depth = message.depth.value();
    json::object out;
    out["type"] = message.type == MessageType::snapshot ? "snapshot" : "update";
    out["product"] = depth.product;
    out["session"] = message.session;
    out["receive_index"] = message.receive_index;
    out["received_us"] = message.received_us;
    out["exchange_time_ns"] = depth.exchange_time_ns ? json::value(*depth.exchange_time_ns) : json::value(nullptr);
    out["exchange_sequence"] = depth.exchange_sequence ? json::value(*depth.exchange_sequence) : json::value(nullptr);
    out["price_increment"] = depth.increments.price.text();
    out["quantity_increment"] = depth.increments.quantity.text();
    auto& levels = out["levels"].emplace_array();
    levels.reserve(depth.levels.size());
    for (const auto& level : depth.levels) {
        levels.push_back({{"side", level.side == BookSide::bid ? "bid" : "ask"},
                          {"price_ticks", level.price_ticks}, {"quantity_units", level.quantity_units}});
    }
    return json::serialize(out);
}

} // namespace marketcore
