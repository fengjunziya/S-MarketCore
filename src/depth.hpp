#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace marketcore {

// A positive decimal step such as "0.01" or "0.05".
class DecimalIncrement {
public:
    explicit DecimalIncrement(std::string_view step);
    std::int64_t units(std::string_view amount) const;
    std::string amount(std::int64_t units) const;
    std::string amount_from_half_units(std::uint64_t half_units) const;
    bool operator==(const DecimalIncrement& other) const {
        return places_ == other.places_ && coefficient_ == other.coefficient_;
    }
    const std::string& text() const { return text_; }

private:
    std::string text_;
    unsigned places_;
    std::int64_t coefficient_;
};

struct ProductIncrements {
    DecimalIncrement price;
    DecimalIncrement quantity;
    bool operator==(const ProductIncrements&) const = default;
};

enum class BookSide { bid, ask };

struct DepthLevel {
    BookSide side;
    std::int64_t price_ticks;
    std::int64_t quantity_units; // Absolute size. Zero in an update removes the level.
    bool operator==(const DepthLevel&) const = default;
};

struct NormalizedDepth {
    std::string product;
    ProductIncrements increments;
    std::optional<std::int64_t> exchange_time_ns;
    std::optional<std::uint64_t> exchange_sequence;
    std::vector<DepthLevel> levels;
};

} // namespace marketcore
