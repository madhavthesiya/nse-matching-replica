#include "replay/matching_replay.hpp"

#include "matching/event_recorder.hpp"
#include "matching/multi_leg.hpp"
#include "matching/order_book.hpp"
#include "nse/parse.hpp"

#include <algorithm>
#include <memory>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace nse::replay {

using namespace nse::data;

const char* to_string(MismatchClass c) {
    switch (c) {
    case MismatchClass::SelfTrade: return "self-trade prevention (known exception)";
    case MismatchClass::SelfTradeIncoming: return "self-trade, incoming cancelled (inferred)";
    case MismatchClass::MultiLeg: return "multi-leg order leg";
    case MismatchClass::StopLoss: return "stop-loss order";
    case MismatchClass::DisclosedQty: return "disclosed quantity (iceberg) involved";
    case MismatchClass::MarketOrder: return "market order";
    case MismatchClass::MarketRemainder: return "order our engine had already dropped";
    case MismatchClass::Modify: return "modify";
    case MismatchClass::Ioc: return "IOC order";
    case MismatchClass::Other: return "plain limit order or cancel (unexplained)";
    case MismatchClass::Count: break;
    }
    return "?";
}

const char* to_string(TradeKind k) {
    switch (k) {
    case TradeKind::Plain: return "plain limit, market and IOC orders only";
    case TradeKind::Iceberg: return "involves an iceberg";
    case TradeKind::StopLoss: return "involves a stop-loss order";
    case TradeKind::MultiLeg: return "involves a multi-leg order";
    case TradeKind::Count: break;
    }
    return "?";
}

namespace {

constexpr std::size_t kExamplesPerClass = 3;
constexpr Jiffies kSelfTradeWindow = 20; // as in the oracle (docs/rules/self-trade-prevention.md)

struct Fill {
    OrderId buy = 0;
    OrderId sell = 0;
    Price price = 0;
    Qty qty = 0;
    friend bool operator==(const Fill&, const Fill&) = default;
};

// Collects the engine's trades for the current event as (buy, sell, price, quantity).
class FillRecorder final : public Listener {
public:
    std::vector<Fill> fills;

    void on_accepted(OrderId) override {}
    void on_rejected(OrderId id, RejectReason) override { rejected.push_back(id); }
    void on_trade(const Trade& t) override {
        if (t.aggressor_side == Side::Buy) {
            fills.push_back({t.aggressor_id, t.resting_id, t.price, t.qty});
        } else {
            fills.push_back({t.resting_id, t.aggressor_id, t.price, t.qty});
        }
    }
    void on_cancelled(OrderId, Qty, CancelReason) override {}
    void on_modified(OrderId, Price, Qty, bool) override {}

    std::vector<OrderId> rejected;
};

// A stop-loss order waiting for its trigger: it is not in the engine's book.
struct ParkedStop {
    Side side = Side::Buy;
    Price price = 0;
    Qty qty = 0;
    bool market = false;
    bool ioc = false;
    Qty disclosed = 0;
};

std::string describe(const std::vector<Fill>& fills) {
    if (fills.empty()) {
        return "none";
    }
    std::string s;
    for (std::size_t i = 0; i < fills.size() && i < 3; ++i) {
        s += (i == 0 ? "" : ", ") + std::to_string(fills[i].buy) + "/" + std::to_string(fills[i].sell) + " " +
             std::to_string(fills[i].qty) + "@" + std::to_string(fills[i].price);
    }
    if (fills.size() > 3) {
        s += ", ... (" + std::to_string(fills.size()) + " fills)";
    }
    return s;
}

const char* kind(const OrderEvent& e) {
    switch (e.activity) {
    case Activity::Entry: return e.market ? "market entry" : e.ioc ? "IOC entry" : "entry";
    case Activity::Modify: return "modify";
    case Activity::Cancel: return "cancel";
    }
    return "?";
}

class MatchingReplay {
public:
    MatchingReplay(const Day& day, const std::vector<BhavRow>& bhav, const MatchingRules& rules,
                   std::vector<EngineCommand>* log)
        : day_(day), rules_(rules), fo_(day.segment == Segment::Fo), oracle_(day, bhav),
          ticks_(infer_tick_sizes(day)), lots_(infer_lot_sizes(day)), log_(log) {
        for (const OrderEvent& o : day.orders) {
            const OrderKey key{o.order_id, o.symbol};
            if (disclosed(o) > 0 && disclosed(o) < o.qty) {
                iceberg_.insert(key);
            }
            if (o.stop_loss) {
                stop_loss_.insert(key);
            }
            if (o.session == Session::Regular && o.activity == Activity::Cancel) {
                cancel_time_.emplace(key, o.time);
            }
            // An F&O order's kind comes from its entry record: some 3-leg cancels carry
            // '*' (docs/data-format.md).
            if (o.activity == Activity::Entry && o.combination == Combination::Spread) {
                spread_.insert(key);
            } else if (o.activity == Activity::Entry && (o.combination == Combination::TwoLeg ||
                                                         o.combination == Combination::ThreeLeg)) {
                multi_leg_.insert(key);
            }
        }
        // Last traded price lookups: every NSE trade by instrument and time, and the
        // previous close for an instrument with no trade yet.
        trade_prices_.resize(day.instruments.size());
        for (const TradeEvent& t : day.trades) {
            trade_prices_[t.symbol].emplace_back(t.time, t.price);
        }
        for (auto& v : trade_prices_) {
            std::stable_sort(v.begin(), v.end(),
                             [](const auto& a, const auto& b) { return a.first < b.first; });
        }
        prev_close_.assign(day.instruments.size(), 0);
        for (const BhavRow& row : bhav) {
            if (const auto id = day.instruments.find(row.symbol, row.series)) {
                prev_close_[*id] = row.prev_close;
            }
        }
    }

    // The NSE adapter's reading of the disclosed-quantity field: an iceberg slice in CM; in
    // F&O it is 0 or the whole quantity, never a slice (docs/rules/disclosed-quantity.md).
    Qty disclosed(const OrderEvent& e) const { return fo_ ? 0 : e.disclosed; }

    MatchingReport run() {
        oracle_.open();
        const std::size_t n = day_.instruments.size();
        books_.resize(n);
        for (SymbolId s = 0; s < n; ++s) {
            resync(s);
        }
        diverged_.assign(n, false);
        traded_.assign(n, false);
        r_.instruments.assign(n, InstrumentResult{});
        for (const std::size_t i : oracle_.regular_events()) {
            event(i);
        }
        r_.oracle = oracle_.finish();
        for (SymbolId s = 0; s < n; ++s) {
            r_.invariant_failures += !books_[s]->check_invariants();
            if (traded_[s]) {
                ++r_.instruments_traded;
                r_.instruments_never_diverged += !diverged_[s];
            }
        }
        return r_;
    }

private:
    // Makes the engine's book for one instrument a copy of NSE's (the oracle's), queue
    // order and iceberg slices included.
    void resync(SymbolId s) {
        books_[s] = std::make_unique<OrderBook>(recorder_, ticks_[s]);
        log({.op = EngineCommand::Op::ResetBook, .symbol = s});
        for (const RestingOrder& o : nse_book(s)) {
            const OrderSlice slice = oracle_.slice(o.id, s);
            if (books_[s]->insert_resting(o.id, o.side, o.price, o.qty, slice.disclosed, slice.shown) ==
                OrderBook::OracleResult::BadSlice) {
                ++r_.resync_bad_slices; // should not happen: the oracle keeps 0 < shown <= qty
                books_[s]->insert_resting(o.id, o.side, o.price, o.qty);
                log({.op = EngineCommand::Op::InsertResting, .symbol = s, .id = o.id, .side = o.side,
                     .price = o.price, .qty = o.qty});
            } else {
                log({.op = EngineCommand::Op::InsertResting, .symbol = s, .id = o.id, .side = o.side,
                     .price = o.price, .qty = o.qty, .disclosed = slice.disclosed, .shown = slice.shown});
            }
        }
    }

    // Whether the orders this event touched show the same slice in our book as in NSE's.
    // The books agreed before the event (or were re-synced), and a slice changes only
    // when its order is entered, modified or filled, so checking these is enough.
    bool same_slices(SymbolId s, OrderId own, const std::vector<Fill>& ours,
                     const std::vector<Fill>& theirs) const {
        const auto same = [&](OrderId id) { return books_[s]->shown(id) == oracle_.slice(id, s).shown; };
        if (!same(own)) {
            return false;
        }
        for (const auto* fills : {&ours, &theirs}) {
            for (const Fill& f : *fills) {
                if (!same(f.buy) || !same(f.sell)) {
                    return false;
                }
            }
        }
        return true;
    }

    // NSE's book for an instrument, without the orders already removed by self-trade
    // prevention whose cancel record hasn't arrived yet.
    std::vector<RestingOrder> nse_book(SymbolId s) const {
        std::vector<RestingOrder> b = oracle_.book(s).snapshot();
        if (!self_trade_pending_.empty()) {
            std::erase_if(b, [&](const RestingOrder& o) { return self_trade_pending_.contains({o.id, s}); });
        }
        return b;
    }

    // Self-trade prevention (docs/rules/self-trade-prevention.md). Walking the resting
    // orders an incoming order would reach, in priority order: one that NSE cancels within
    // kSelfTradeWindow of the arrival, without trading it in this event, is taken to be
    // the same client's, so it is removed and the incoming order goes on past it. NSE's
    // cancel record is the only evidence available: the files carry no client IDs.
    void prevent_self_trades(OrderBook& book, OrderId id, Side side, bool market, Price price, Qty qty,
                             Jiffies time, const std::unordered_set<OrderId>& nse_parties) {
        // A multi-leg leg stopped early is the multi-leg rule's doing, not a self-trade
        // (Mode O counts those legs apart too).
        if (!rules_.self_trade_prevention || current_leg_) {
            return;
        }
        std::vector<OrderId> removed;
        for (const RestingOrder& o : book.snapshot()) {
            if (qty <= 0) {
                break;
            }
            if (o.side == side || o.id == id) {
                continue;
            }
            const bool crosses = market || (side == Side::Buy ? o.price <= price : o.price >= price);
            if (!crosses) {
                continue; // snapshot is best-first per side, but both sides are listed
            }
            const auto c = cancel_time_.find({o.id, current_symbol_});
            if (c != cancel_time_.end() && c->second >= time && c->second <= time + kSelfTradeWindow &&
                !nse_parties.contains(o.id)) {
                removed.push_back(o.id);
            } else {
                // The whole order, even for an iceberg that would give only a slice and
                // let the walk reach further: counting slices found ~36 more "self-trades"
                // whose cancels came 6-20 jiffies later (with whole orders, 37 of 41 come
                // within 3), and matched no more trades: coincidences.
                qty -= o.qty;
            }
        }
        for (const OrderId r : removed) {
            book.remove_resting(r);
            log({.op = EngineCommand::Op::RemoveResting, .symbol = current_symbol_, .id = r});
            self_trade_pending_.insert({r, current_symbol_});
            ++r_.self_trade_removed;
        }
        r_.self_trade_events += !removed.empty();
    }

    // NSE's last traded price for an instrument before time t: the auction price at the
    // open, the previous close if it has not traded at all.
    Price last_traded_price(SymbolId s, Jiffies t) const {
        const auto& v = trade_prices_[s];
        const auto it = std::lower_bound(v.begin(), v.end(), t,
                                         [](const auto& p, Jiffies time) { return p.first < time; });
        return it == v.begin() ? prev_close_[s] : std::prev(it)->second;
    }

    // Market price protection (docs/rules/market-price-protection.md): the worst price a
    // market order may trade at, on the tick grid.
    Price protection_limit(SymbolId s, Side side) const {
        const Price ltp = last_traded_price(s, now_);
        const Price tick = ticks_[s];
        const Price pct = rules_.market_protection_pct;
        const Price min = rules_.market_protection_min;
        if (side == Side::Buy) {
            const Price cap = std::max(ltp * (100 + pct) / 100, ltp + min); // rounds down
            return cap - cap % tick;
        }
        const Price floor = std::min((ltp * (100 - pct) + 99) / 100, ltp - min); // rounds up
        return std::max(tick, (floor + tick - 1) / tick * tick);
    }

    // A market day order's remainder rests at the best price on its own side (or the last
    // traded price) when no counter orders are left; otherwise NSE cancels it, as the
    // engine already has (docs/rules/market-price-protection.md).
    void rest_market_remainder(OrderBook& book, OrderId id, Side side, Qty qty, Qty disclosed) {
        for (const Fill& f : recorder_.fills) {
            if (f.buy == id || f.sell == id) {
                qty -= f.qty;
            }
        }
        const bool counter_left = side == Side::Buy ? book.best_ask().has_value() : book.best_bid().has_value();
        if (qty <= 0 || counter_left) {
            return;
        }
        const auto best = side == Side::Buy ? book.best_bid() : book.best_ask();
        const Price at = best ? *best : last_traded_price(current_symbol_, now_);
        book.insert_resting(id, side, at, qty, disclosed);
        log({.op = EngineCommand::Op::InsertResting, .symbol = current_symbol_, .id = id, .side = side,
             .price = at, .qty = qty, .disclosed = disclosed});
        ++r_.market_remainders_rested;
    }

    void submit(OrderBook& book, OrderId id, Side side, bool market, bool ioc, Price price, Qty qty,
                Qty disclosed) {
        OrderType type = market ? OrderType::Market : ioc ? OrderType::Ioc : OrderType::Limit;
        const bool band = rules_.market_protection_pct > 0 && (!fo_ || rules_.market_protection_fo);
        const bool market_day = market && !ioc && band;
        if (market && band) {
            // Trades up to the protection limit; what is left is cancelled, as for an IOC.
            type = OrderType::Ioc;
            price = protection_limit(current_symbol_, side);
            market = false;
            ++r_.market_orders_protected;
        }
        prevent_self_trades(book, id, side, market, price, qty, now_, nse_parties_);
        NewOrder o;
        o.id = id;
        o.side = side;
        o.type = type;
        o.price = price;
        o.qty = qty;
        o.disclosed = disclosed;
        book.add(o);
        log({.op = EngineCommand::Op::Add, .symbol = current_symbol_, .order = o});
        if (market_day) {
            rest_market_remainder(book, id, side, qty, disclosed);
        }
    }

    // A multi-leg order (docs/rules/multi-leg-orders.md), at its first leg: the engine
    // works out for all legs at once how many units the order trades; each leg's share is
    // kept for its own record. The legs' entry records come back to back in one jiffy.
    void plan_multi_leg(std::size_t index) {
        const OrderEvent& first = day_.orders[index];
        std::vector<Leg<OrderBook>> legs;
        std::vector<OrderKey> keys;
        Qty g = 0;
        Qty lot = 0;
        for (std::size_t j = index; j < day_.orders.size(); ++j) {
            const OrderEvent& o = day_.orders[j];
            if (o.order_id != first.order_id || o.time != first.time || o.activity != Activity::Entry ||
                !multi_leg_.contains({o.order_id, o.symbol})) {
                break;
            }
            legs.push_back({books_[o.symbol].get(), NewOrder{o.order_id, o.side, OrderType::Ioc, o.price, o.qty}});
            keys.push_back({o.order_id, o.symbol});
            g = std::gcd(g, o.qty);
            lot = std::gcd(lot, lots_[o.symbol]);
        }
        // One unit is every leg's share of the quantity ratio, in whole lots.
        const Qty units = lot > 0 && g % lot == 0 ? g / lot : 0;
        const Qty done = multi_leg_units<OrderBook>(legs, units);
        for (std::size_t i = 0; i < legs.size(); ++i) {
            leg_share_[keys[i]] = units > 0 ? done * (legs[i].order.qty / units) : 0;
        }
        ++r_.multi_leg_orders;
        r_.multi_leg_orders_traded += done > 0;
    }

    void submit_leg(OrderBook& book, std::size_t index) {
        const OrderEvent& e = day_.orders[index];
        const OrderKey key{e.order_id, e.symbol};
        if (!leg_share_.contains(key)) {
            plan_multi_leg(index);
        }
        const Qty share = leg_share_[key];
        leg_share_.erase(key);
        const NewOrder o{e.order_id, e.side, OrderType::Ioc, e.price, e.qty};
        book.add_leg(o, share);
        log({.op = EngineCommand::Op::AddLeg, .symbol = current_symbol_, .order = o, .qty = share});
    }

    void event(std::size_t index) {
        const OrderEvent& e = day_.orders[index];
        const SymbolId s = e.symbol;
        const OrderKey key{e.order_id, s};
        OrderBook& book = *books_[s];
        const std::vector<std::size_t>& theirs_idx = oracle_.trades_of(index);

        // Did NSE trade with, or does this event touch, an order our engine already dropped?
        bool dropped = false;
        for (const std::size_t k : theirs_idx) {
            for (const OrderId party : {day_.trades[k].buy_id, day_.trades[k].sell_id}) {
                if (party != e.order_id && !book.contains(party) && !parked_.contains({party, s})) {
                    dropped = true;
                }
            }
        }

        recorder_.fills.clear();
        recorder_.rejected.clear();
        now_ = e.time;
        current_symbol_ = s;
        current_leg_ = multi_leg_.contains(key);
        nse_parties_.clear();
        for (const std::size_t k : theirs_idx) {
            nse_parties_.insert(day_.trades[k].buy_id);
            nse_parties_.insert(day_.trades[k].sell_id);
        }
        const Qty dq = disclosed(e);
        bool stop_loss = e.stop_loss;
        if (spread_.contains(key)) {
            // NSE matches spread orders in a separate spread book (docs/data-format.md).
            ++r_.spread_events;
        } else {
            r_.multi_leg_events += current_leg_ && e.activity == Activity::Entry;
            switch (e.activity) {
            case Activity::Entry:
                if (const auto it = parked_.find(key); it != parked_.end()) {
                    // The repeated entry record: the stop-loss triggered (docs/rules/stop-loss-trigger.md).
                    const ParkedStop p = it->second;
                    parked_.erase(it);
                    stop_loss = true;
                    submit(book, e.order_id, p.side, p.market, p.ioc, p.price, p.qty, p.disclosed);
                } else if (e.stop_loss) {
                    parked_[key] = ParkedStop{e.side, e.price, e.qty, e.market, e.ioc, dq};
                } else if (current_leg_ && rules_.multi_leg) {
                    submit_leg(book, index);
                } else {
                    submit(book, e.order_id, e.side, e.market, e.ioc, e.price, e.qty, dq);
                }
                break;
            case Activity::Modify:
                if (book.contains(e.order_id)) {
                    if (e.market || e.price == 0) {
                        book.cancel(e.order_id);
                        log({.op = EngineCommand::Op::Cancel, .symbol = s, .id = e.order_id});
                        submit(book, e.order_id, e.side, true, false, 0, e.qty, dq);
                    } else {
                        prevent_self_trades(book, e.order_id, e.side, false, e.price, e.qty, now_, nse_parties_);
                        book.modify(e.order_id, e.price, e.qty, dq);
                        log({.op = EngineCommand::Op::Modify, .symbol = s, .id = e.order_id, .price = e.price,
                             .qty = e.qty, .disclosed = dq});
                    }
                } else if (const auto it = parked_.find(key); it != parked_.end()) {
                    stop_loss = true;
                    if (!e.stop_loss) {
                        // The modify drops the trigger: from now on an ordinary order.
                        parked_.erase(it);
                        submit(book, e.order_id, e.side, e.market, e.ioc, e.price, e.qty, dq);
                    } else {
                        it->second.price = e.price;
                        it->second.qty = e.qty;
                        it->second.market = e.market;
                        it->second.disclosed = dq;
                    }
                } else {
                    dropped = true;
                }
                break;
            case Activity::Cancel:
                if (book.contains(e.order_id)) {
                    book.cancel(e.order_id);
                    log({.op = EngineCommand::Op::Cancel, .symbol = s, .id = e.order_id});
                } else if (parked_.erase(key) > 0) {
                    stop_loss = true;
                } else {
                    self_trade_pending_.erase(key); // already removed by self-trade prevention
                }
                // Otherwise an IOC or market remainder our engine already cancelled: nothing to do.
                break;
            }
        }
        log({.op = EngineCommand::Op::EndEvent, .symbol = s, .activity = e.activity}); // the engine's work ends here

        const std::size_t self_trades_before = oracle_.report().self_trade_events;
        const std::size_t incoming_cancelled_before = oracle_.report().ioc_stopped_incoming_cancelled;
        oracle_.step(index);

        std::vector<Fill> theirs;
        theirs.reserve(theirs_idx.size());
        for (const std::size_t k : theirs_idx) {
            const TradeEvent& t = day_.trades[k];
            theirs.push_back({t.buy_id, t.sell_id, t.price, t.qty});
        }
        ++r_.events;
        r_.nse_trades += theirs.size();
        r_.events_with_nse_trades += !theirs.empty();
        r_.events_with_our_trades += !recorder_.fills.empty();
        r_.engine_rejections += recorder_.rejected.size();
        traded_[s] = traded_[s] || !theirs.empty();

        InstrumentResult& ir = r_.instruments[s];
        ir.nse_trades += theirs.size();
        ir.our_trades += recorder_.fills.size();
        for (const Fill& f : recorder_.fills) {
            for (const std::uint64_t v : {f.buy, f.sell, static_cast<std::uint64_t>(f.price),
                                          static_cast<std::uint64_t>(f.qty)}) {
                ir.our_trades_hash = fnv_mix(ir.our_trades_hash, v);
            }
        }
        Qty event_qty = 0;
        for (const Fill& f : theirs) {
            const auto k = static_cast<std::size_t>(kind_of(f, s));
            ++r_.nse_trades_by_kind[k];
            event_qty += f.qty;
        }
        r_.nse_qty += event_qty;
        // NSE's trades in this event count as matched (and before divergence, if the
        // instrument has not diverged yet).
        const auto count_matched = [&] {
            r_.trades_matched += theirs.size();
            r_.qty_matched += event_qty;
            ir.trades_matched += theirs.size();
            for (const Fill& f : theirs) {
                ++r_.trades_matched_by_kind[static_cast<std::size_t>(kind_of(f, s))];
            }
            if (!diverged_[s]) {
                r_.trades_matched_before_divergence += theirs.size();
                r_.qty_matched_before_divergence += event_qty;
                ir.trades_matched_before_divergence += theirs.size();
                for (const Fill& f : theirs) {
                    ++r_.trades_matched_before_divergence_by_kind[static_cast<std::size_t>(kind_of(f, s))];
                }
            }
        };

        const bool fills_ok = recorder_.fills == theirs;
        const bool book_ok = fills_ok && book.snapshot() == nse_book(s) &&
                             same_slices(s, e.order_id, recorder_.fills, theirs);
        if (fills_ok && book_ok) {
            ++r_.events_matched;
            count_matched();
            return;
        }

        (fills_ok ? r_.events_book_mismatch : r_.events_fill_mismatch) += 1;
        if (fills_ok) {
            count_matched(); // the fills were right; the book went wrong
        }
        diverged_[s] = true;
        ++ir.differences;
        r_.invariant_failures += !book.check_invariants();

        MismatchClass c = MismatchClass::Other;
        const auto involves_iceberg = [&] {
            if (iceberg_.contains(key)) {
                return true;
            }
            for (const auto* list : {&theirs, &recorder_.fills}) {
                for (const Fill& f : *list) {
                    if (iceberg_.contains({f.buy, s}) || iceberg_.contains({f.sell, s})) {
                        return true;
                    }
                }
            }
            return false;
        };
        if (oracle_.report().self_trade_events != self_trades_before) {
            c = MismatchClass::SelfTrade;
        } else if (oracle_.report().ioc_stopped_incoming_cancelled != incoming_cancelled_before) {
            c = MismatchClass::SelfTradeIncoming;
        } else if (current_leg_) {
            c = MismatchClass::MultiLeg;
        } else if (stop_loss) {
            c = MismatchClass::StopLoss;
        } else if (involves_iceberg()) {
            c = MismatchClass::DisclosedQty;
        } else if (e.market) {
            c = MismatchClass::MarketOrder;
        } else if (dropped) {
            c = MismatchClass::MarketRemainder;
        } else if (e.activity == Activity::Modify) {
            c = MismatchClass::Modify;
        } else if (e.ioc) {
            c = MismatchClass::Ioc;
        }
        const auto ci = static_cast<std::size_t>(c);
        ++r_.by_class[ci];
        r_.trades_by_class[ci] += theirs.size();
        r_.qty_by_class[ci] += event_qty;
        auto& affected = r_.instruments_by_class[ci];
        if (std::find(affected.begin(), affected.end(), s) == affected.end()) {
            affected.push_back(s);
        }
        const std::string what = format_time_of_day(e.time) + " " + day_.instruments.name(s) + " " + kind(e) +
                                 " " + std::to_string(e.order_id) + " " + to_string(e.side) + " " +
                                 std::to_string(e.qty) + "@" + std::to_string(e.price) +
                                 (fills_ok ? " | fills match, book differs"
                                           : " | ours: " + describe(recorder_.fills) + " | NSE: " + describe(theirs));
        r_.differences.push_back({c, what});
        if (examples_[ci] < kExamplesPerClass) {
            ++examples_[ci];
            r_.examples.push_back(std::string(to_string(c)) + " | " + what);
        }
        resync(s);
    }

    void log(const EngineCommand& c) {
        if (log_ != nullptr) {
            log_->push_back(c);
        }
    }

    using KeySet = std::unordered_set<OrderKey, OrderKeyHash>;

    const Day& day_;
    MatchingRules rules_;
    bool fo_; // the F&O segment
    OracleReplay oracle_;
    std::vector<Price> ticks_;
    std::unordered_map<OrderKey, Jiffies, OrderKeyHash> cancel_time_; // regular-market cancel records
    KeySet self_trade_pending_;               // removed, cancel record not yet seen
    std::unordered_set<OrderId> nse_parties_; // orders in NSE's trades for this event (one book)
    Jiffies now_ = 0;
    SymbolId current_symbol_ = 0;
    bool current_leg_ = false; // this event is a multi-leg order's leg
    std::vector<std::vector<std::pair<Jiffies, Price>>> trade_prices_; // per instrument, by time
    std::vector<Price> prev_close_;
    FillRecorder recorder_;
    std::vector<std::unique_ptr<OrderBook>> books_;
    std::unordered_map<OrderKey, ParkedStop, OrderKeyHash> parked_;
    KeySet iceberg_;
    KeySet stop_loss_; // entered with a trigger at any point
    KeySet multi_leg_; // F&O: legs of 2-leg and 3-leg orders
    KeySet spread_;    // F&O: spread-order legs
    std::vector<Qty> lots_;                                     // per instrument (1 in CM)
    std::unordered_map<OrderKey, Qty, OrderKeyHash> leg_share_; // legs planned, not yet sent

    TradeKind kind_of(const Fill& f, SymbolId s) const {
        const auto either = [&](const KeySet& set) {
            return set.contains({f.buy, s}) || set.contains({f.sell, s});
        };
        if (either(iceberg_)) {
            return TradeKind::Iceberg;
        }
        if (either(stop_loss_)) {
            return TradeKind::StopLoss;
        }
        if (either(multi_leg_)) {
            return TradeKind::MultiLeg;
        }
        return TradeKind::Plain;
    }
    std::vector<bool> diverged_;
    std::vector<bool> traded_;
    std::array<std::size_t, static_cast<std::size_t>(MismatchClass::Count)> examples_{};
    MatchingReport r_;
    std::vector<EngineCommand>* log_ = nullptr;
};

} // namespace

MatchingReport run_matching(const Day& day, const std::vector<BhavRow>& bhavcopy,
                            const MatchingRules& rules, std::vector<EngineCommand>* engine_log) {
    return MatchingReplay(day, bhavcopy, rules, engine_log).run();
}

std::vector<Price> engine_tick_sizes(const Day& day) { return infer_tick_sizes(day); }

} // namespace nse::replay
