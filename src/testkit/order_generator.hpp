#pragma once

// Seeded random command generator for differential testing. The same seed always
// produces the same command sequence on every compiler and machine (it uses its
// own small RNG, not <random>'s distributions, whose output is implementation-defined).

#include "matching/api.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace nse::testkit {

// splitmix64: tiny, fast, and fully specified, so results reproduce everywhere.
class Rng {
public:
    explicit Rng(std::uint64_t seed) : state_(seed) {}
    std::uint64_t next();
    std::uint64_t below(std::uint64_t n);                 // uniform-ish in [0, n), n > 0
    std::int64_t between(std::int64_t lo, std::int64_t hi); // inclusive, lo <= hi
    bool percent(std::uint32_t pct);                      // true with probability pct/100

private:
    std::uint64_t state_;
};

struct Command {
    enum class Kind : std::uint8_t { New, Cancel, Modify };
    Kind kind = Kind::New;
    NewOrder order;     // for New
    OrderId id = 0;     // for Cancel and Modify
    Price price = 0;    // for Modify
    Qty qty = 0;        // for Modify
    Qty disclosed = 0;  // for Modify
};

std::string to_string(const Command& command);

template <class Book>
void apply(Book& book, const Command& c) {
    switch (c.kind) {
    case Command::Kind::New:
        book.add(c.order);
        break;
    case Command::Kind::Cancel:
        book.cancel(c.id);
        break;
    case Command::Kind::Modify:
        book.modify(c.id, c.price, c.qty, c.disclosed);
        break;
    }
}

struct GeneratorConfig {
    Price tick = 5;
    Price start_mid = 100'000; // Rs 1,000.00
    // Relative weights of command kinds. The cancel weight grows with the book size
    // (cancel_weight * book_size / target_book_size), which keeps the book roughly
    // at the target size.
    std::uint32_t limit_weight = 50;
    std::uint32_t ioc_weight = 5;
    std::uint32_t market_weight = 3;
    std::uint32_t modify_weight = 20;
    std::uint32_t cancel_weight = 15;
    std::uint32_t bad_weight = 2; // deliberately invalid commands
    std::uint32_t crossing_pct = 25; // share of limit/IOC orders priced to cross
    // Share of limit orders with a disclosed quantity (icebergs). 0 draws no extra
    // random numbers, so seeds from before icebergs give the same commands.
    std::uint32_t iceberg_pct = 20;
    std::size_t target_book_size = 300;
};

class OrderGenerator {
public:
    OrderGenerator(std::uint64_t seed, GeneratorConfig config = {});

    // The next command. book_size is the number of resting orders right now.
    Command next(std::size_t book_size);

    // One leg of a multi-leg order on this book: an IOC order with a random side, priced
    // like any other order here (crossing_pct of them aggressive). Legs never rest, so
    // the generator doesn't track them.
    NewOrder leg(OrderId id, Qty qty);

    // Forget orders that are no longer resting, so cancels and modifies mostly hit
    // live orders. is_live answers for the current book.
    void prune(const std::function<bool(OrderId)>& is_live);

private:
    struct Tracked {
        OrderId id;
        Side side;
        Price price;
        Qty qty;
        Qty disclosed;
    };

    Command new_order(OrderType type);
    Command cancel();
    Command modify();
    Command bad_command();
    Price limit_price(Side side);
    Qty random_qty();
    Qty random_disclosed(Qty qty);
    void walk_mid();

    Rng rng_;
    GeneratorConfig cfg_;
    Price mid_;
    OrderId next_id_ = 1;
    std::vector<Tracked> live_; // orders that may still be resting
};

} // namespace nse::testkit
