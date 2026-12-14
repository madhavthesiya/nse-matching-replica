#include "testkit/order_generator.hpp"

#include "matching/event_recorder.hpp"

#include <algorithm>

namespace nse::testkit {

// ---------------------------------------------------------------------------
// Rng
// ---------------------------------------------------------------------------

std::uint64_t Rng::next() {
    std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

std::uint64_t Rng::below(std::uint64_t n) { return next() % n; } // tiny bias is fine for tests

std::int64_t Rng::between(std::int64_t lo, std::int64_t hi) {
    const auto span = static_cast<std::uint64_t>(hi - lo) + 1;
    return lo + static_cast<std::int64_t>(below(span));
}

bool Rng::percent(std::uint32_t pct) { return below(100) < pct; }

// ---------------------------------------------------------------------------
// Command text, for failure messages
// ---------------------------------------------------------------------------

std::string to_string(const Command& c) {
    switch (c.kind) {
    case Command::Kind::New: {
        const char* type = c.order.type == OrderType::Limit ? "limit"
                           : c.order.type == OrderType::Ioc ? "ioc"
                                                            : "market";
        return "new " + std::string(type) + " " + to_string(c.order.side) + " id " +
               std::to_string(c.order.id) + " " + std::to_string(c.order.qty) + "@" +
               std::to_string(c.order.price) +
               (c.order.disclosed != 0 ? " dq " + std::to_string(c.order.disclosed) : "");
    }
    case Command::Kind::Cancel:
        return "cancel id " + std::to_string(c.id);
    case Command::Kind::Modify:
        return "modify id " + std::to_string(c.id) + " to " + std::to_string(c.qty) + "@" +
               std::to_string(c.price) +
               (c.disclosed != 0 ? " dq " + std::to_string(c.disclosed) : "");
    }
    return "?";
}

// ---------------------------------------------------------------------------
// OrderGenerator
// ---------------------------------------------------------------------------

OrderGenerator::OrderGenerator(std::uint64_t seed, GeneratorConfig config)
    : rng_(seed), cfg_(config), mid_(config.start_mid) {}

void OrderGenerator::walk_mid() {
    // The "fair price" drifts one tick at a time, so the book moves like a real one.
    if (rng_.percent(10)) {
        mid_ += rng_.percent(50) ? cfg_.tick : -cfg_.tick;
        mid_ = std::max(mid_, 100 * cfg_.tick);
    }
}

Price OrderGenerator::limit_price(Side side) {
    const Price dir = side == Side::Buy ? 1 : -1;
    if (rng_.percent(cfg_.crossing_pct)) {
        // Aggressive: priced through the mid, so it usually trades.
        return mid_ + dir * rng_.between(1, 4) * cfg_.tick;
    }
    // Passive: behind the mid, so it usually rests.
    return std::max(cfg_.tick, mid_ - dir * rng_.between(0, 10) * cfg_.tick);
}

Qty OrderGenerator::random_qty() {
    // Mostly small orders, sometimes a big one that sweeps several levels.
    return rng_.percent(5) ? rng_.between(100, 1000) : rng_.between(1, 100);
}

// A disclosed quantity: usually a real iceberg slice (about a tenth to a half of the
// order, as on NSE), sometimes the whole order (NSE often sends that), sometimes tiny.
Qty OrderGenerator::random_disclosed(Qty qty) {
    switch (rng_.below(4)) {
    case 0:
        return qty;
    case 1:
        return rng_.between(1, 3);
    default:
        return std::max<Qty>(1, qty / rng_.between(2, 10));
    }
}

Command OrderGenerator::new_order(OrderType type) {
    Command c;
    c.kind = Command::Kind::New;
    c.order.id = next_id_++;
    c.order.side = rng_.percent(50) ? Side::Buy : Side::Sell;
    c.order.type = type;
    c.order.qty = random_qty();
    c.order.price = type == OrderType::Market ? 0 : limit_price(c.order.side);
    if (type == OrderType::Limit && cfg_.iceberg_pct > 0 && rng_.percent(cfg_.iceberg_pct)) {
        c.order.disclosed = random_disclosed(c.order.qty);
    }
    if (type == OrderType::Limit) {
        live_.push_back(
            Tracked{c.order.id, c.order.side, c.order.price, c.order.qty, c.order.disclosed});
    }
    return c;
}

Command OrderGenerator::cancel() {
    Command c;
    c.kind = Command::Kind::Cancel;
    if (live_.empty()) {
        c.id = next_id_ + 1'000'000; // unknown: never issued
        return c;
    }
    const auto i = static_cast<std::size_t>(rng_.below(live_.size()));
    c.id = live_[i].id;
    live_[i] = live_.back(); // forget it; a repeat cancel would just be rejected
    live_.pop_back();
    return c;
}

Command OrderGenerator::modify() {
    if (live_.empty()) {
        return new_order(OrderType::Limit);
    }
    Tracked& t = live_[static_cast<std::size_t>(rng_.below(live_.size()))];
    Command c;
    c.kind = Command::Kind::Modify;
    c.id = t.id;
    switch (rng_.below(3)) {
    case 0: // reduce at the same price: keeps priority (unless already partly filled below it)
        c.price = t.price;
        c.qty = std::max<Qty>(1, t.qty / 2);
        break;
    case 1: // increase at the same price: loses priority
        c.price = t.price;
        c.qty = t.qty + rng_.between(1, 50);
        break;
    default: // new price: loses priority, and may cross and trade
        c.price = std::max(cfg_.tick, t.price + rng_.between(-5, 5) * cfg_.tick);
        c.qty = t.qty;
        break;
    }
    // NSE's modify repeats the disclosed quantity; sometimes it changes it.
    c.disclosed = t.disclosed;
    if (cfg_.iceberg_pct > 0 && rng_.percent(cfg_.iceberg_pct)) {
        c.disclosed = rng_.percent(25) ? 0 : random_disclosed(c.qty);
    }
    t.price = c.price;
    t.qty = c.qty;
    t.disclosed = c.disclosed;
    return c;
}

Command OrderGenerator::bad_command() {
    Command c = new_order(OrderType::Limit);
    if (!live_.empty() && live_.back().id == c.order.id) {
        live_.pop_back(); // this one will be rejected, so don't track it
    }
    switch (rng_.below(cfg_.iceberg_pct > 0 ? 8 : 7)) {
    case 0:
        c.order.qty = 0;
        break;
    case 1:
        c.order.qty = -rng_.between(1, 100);
        break;
    case 2:
        c.order.price += 1; // off tick
        break;
    case 3:
        c.order.price = 0;
        break;
    case 4: // duplicate of an order that may still be resting
        if (!live_.empty()) {
            c.order.id = live_[static_cast<std::size_t>(rng_.below(live_.size()))].id;
        }
        break;
    case 5: // modify an unknown order
        c = Command{};
        c.kind = Command::Kind::Modify;
        c.id = next_id_ + 1'000'000;
        c.price = mid_;
        c.qty = 10;
        break;
    case 7: // a negative disclosed quantity
        c.order.disclosed = -rng_.between(1, 10);
        break;
    default: // modify a known order to an invalid quantity or price
        if (!live_.empty()) {
            const Tracked& t = live_[static_cast<std::size_t>(rng_.below(live_.size()))];
            c = Command{};
            c.kind = Command::Kind::Modify;
            c.id = t.id;
            c.price = rng_.percent(50) ? t.price + 2 : t.price;
            c.qty = rng_.percent(50) ? 0 : t.qty;
        }
        break;
    }
    return c;
}

Command OrderGenerator::next(std::size_t book_size) {
    walk_mid();
    const auto cancel_w = static_cast<std::uint32_t>(
        cfg_.cancel_weight * book_size / std::max<std::size_t>(1, cfg_.target_book_size));
    const std::uint32_t total = cfg_.limit_weight + cfg_.ioc_weight + cfg_.market_weight +
                                cfg_.modify_weight + cancel_w + cfg_.bad_weight;
    auto roll = static_cast<std::uint32_t>(rng_.below(total));

    if (roll < cfg_.limit_weight) {
        return new_order(OrderType::Limit);
    }
    roll -= cfg_.limit_weight;
    if (roll < cfg_.ioc_weight) {
        return new_order(OrderType::Ioc);
    }
    roll -= cfg_.ioc_weight;
    if (roll < cfg_.market_weight) {
        return new_order(OrderType::Market);
    }
    roll -= cfg_.market_weight;
    if (roll < cfg_.modify_weight) {
        return modify();
    }
    roll -= cfg_.modify_weight;
    if (roll < cancel_w) {
        return cancel();
    }
    return bad_command();
}

NewOrder OrderGenerator::leg(OrderId id, Qty qty) {
    walk_mid();
    NewOrder o;
    o.id = id;
    o.side = rng_.percent(50) ? Side::Buy : Side::Sell;
    o.type = OrderType::Ioc;
    o.price = limit_price(o.side);
    o.qty = qty;
    return o;
}

void OrderGenerator::prune(const std::function<bool(OrderId)>& is_live) {
    std::erase_if(live_, [&](const Tracked& t) { return !is_live(t.id); });
}

} // namespace nse::testkit
