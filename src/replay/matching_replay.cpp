#include "replay/matching_replay.hpp"

#include "matching/event_recorder.hpp"
#include "matching/order_book.hpp"
#include "nse/parse.hpp"

#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace nse::replay {

using namespace nse::data;

const char* to_string(MismatchClass c) {
    switch (c) {
    case MismatchClass::SelfTrade: return "self-trade prevention (known exception)";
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
    MatchingReplay(const Day& day, const std::vector<BhavRow>& bhav, const MatchingRules& rules)
        : day_(day), rules_(rules), oracle_(day, bhav), ticks_(infer_tick_sizes(day)) {
        for (const OrderEvent& o : day.orders) {
            if (o.disclosed > 0 && o.disclosed < o.qty) {
                iceberg_.insert(o.order_id);
            }
            if (o.session == Session::Regular && o.activity == Activity::Cancel) {
                cancel_time_.emplace(o.order_id, o.time);
            }
        }
    }

    MatchingReport run() {
        oracle_.open();
        const std::size_t n = day_.instruments.size();
        books_.resize(n);
        for (SymbolId s = 0; s < n; ++s) {
            resync(s);
        }
        diverged_.assign(n, false);
        traded_.assign(n, false);
        for (const std::size_t i : oracle_.regular_events()) {
            event(i);
        }
        r_.oracle = oracle_.finish();
        for (SymbolId s = 0; s < n; ++s) {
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
        for (const RestingOrder& o : nse_book(s)) {
            const OrderSlice slice = oracle_.slice(o.id);
            if (books_[s]->insert_resting(o.id, o.side, o.price, o.qty, slice.disclosed, slice.shown) ==
                OrderBook::OracleResult::BadSlice) {
                ++r_.resync_bad_slices; // should not happen: the oracle keeps 0 < shown <= qty
                books_[s]->insert_resting(o.id, o.side, o.price, o.qty);
            }
        }
    }

    // Whether the orders this event touched show the same slice in our book as in NSE's.
    // The books agreed before the event (or were re-synced), and a slice changes only
    // when its order is entered, modified or filled, so checking these is enough.
    bool same_slices(SymbolId s, OrderId own, const std::vector<Fill>& ours,
                     const std::vector<Fill>& theirs) const {
        const auto same = [&](OrderId id) { return books_[s]->shown(id) == oracle_.slice(id).shown; };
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
            std::erase_if(b, [&](const RestingOrder& o) { return self_trade_pending_.contains(o.id); });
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
        if (!rules_.self_trade_prevention) {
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
            const auto c = cancel_time_.find(o.id);
            if (c != cancel_time_.end() && c->second >= time && c->second <= time + kSelfTradeWindow &&
                !nse_parties.contains(o.id)) {
                removed.push_back(o.id);
            } else {
                // The whole order, even for an iceberg that would give only a slice and
                // let the walk reach further: counting slices found ~36 more "self-trades"
                // whose cancels came 4-20 jiffies later (coincidence, not NSE's 1-3), and
                // matched no more trades.
                qty -= o.qty;
            }
        }
        for (const OrderId r : removed) {
            book.remove_resting(r);
            self_trade_pending_.insert(r);
            ++r_.self_trade_removed;
        }
        r_.self_trade_events += !removed.empty();
    }

    void submit(OrderBook& book, OrderId id, Side side, bool market, bool ioc, Price price, Qty qty,
                Qty disclosed) {
        prevent_self_trades(book, id, side, market, price, qty, now_, nse_parties_);
        NewOrder o;
        o.id = id;
        o.side = side;
        o.type = market ? OrderType::Market : ioc ? OrderType::Ioc : OrderType::Limit;
        o.price = price;
        o.qty = qty;
        o.disclosed = disclosed;
        book.add(o);
    }

    void event(std::size_t index) {
        const OrderEvent& e = day_.orders[index];
        const SymbolId s = e.symbol;
        OrderBook& book = *books_[s];
        const std::vector<std::size_t>& theirs_idx = oracle_.trades_of(index);

        // Did NSE trade with, or does this event touch, an order our engine already dropped?
        bool dropped = false;
        for (const std::size_t k : theirs_idx) {
            for (const OrderId party : {day_.trades[k].buy_id, day_.trades[k].sell_id}) {
                if (party != e.order_id && !book.contains(party) && !parked_.contains(party)) {
                    dropped = true;
                }
            }
        }

        recorder_.fills.clear();
        now_ = e.time;
        nse_parties_.clear();
        for (const std::size_t k : theirs_idx) {
            nse_parties_.insert(day_.trades[k].buy_id);
            nse_parties_.insert(day_.trades[k].sell_id);
        }
        bool stop_loss = e.stop_loss;
        switch (e.activity) {
        case Activity::Entry:
            if (const auto it = parked_.find(e.order_id); it != parked_.end()) {
                // The repeated entry record: the stop-loss triggered (docs/rules/stop-loss-trigger.md).
                const ParkedStop p = it->second;
                parked_.erase(it);
                stop_loss = true;
                submit(book, e.order_id, p.side, p.market, p.ioc, p.price, p.qty, p.disclosed);
            } else if (e.stop_loss) {
                parked_[e.order_id] = ParkedStop{e.side, e.price, e.qty, e.market, e.ioc, e.disclosed};
            } else {
                submit(book, e.order_id, e.side, e.market, e.ioc, e.price, e.qty, e.disclosed);
            }
            break;
        case Activity::Modify:
            if (book.contains(e.order_id)) {
                if (e.market || e.price == 0) {
                    book.cancel(e.order_id);
                    submit(book, e.order_id, e.side, true, false, 0, e.qty, e.disclosed);
                } else {
                    prevent_self_trades(book, e.order_id, e.side, false, e.price, e.qty, now_, nse_parties_);
                    book.modify(e.order_id, e.price, e.qty, e.disclosed);
                }
            } else if (const auto it = parked_.find(e.order_id); it != parked_.end()) {
                it->second.price = e.price;
                it->second.qty = e.qty;
                it->second.market = e.market;
                it->second.disclosed = e.disclosed;
                stop_loss = true;
            } else {
                dropped = true;
            }
            break;
        case Activity::Cancel:
            if (book.contains(e.order_id)) {
                book.cancel(e.order_id);
            } else if (parked_.erase(e.order_id) > 0) {
                stop_loss = true;
            } else {
                self_trade_pending_.erase(e.order_id); // already removed by self-trade prevention
            }
            // Otherwise an IOC or market remainder our engine already cancelled: nothing to do.
            break;
        }

        const std::size_t self_trades_before = oracle_.report().self_trade_events;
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
        traded_[s] = traded_[s] || !theirs.empty();

        const bool fills_ok = recorder_.fills == theirs;
        const bool book_ok = fills_ok && book.snapshot() == nse_book(s) &&
                             same_slices(s, e.order_id, recorder_.fills, theirs);
        if (fills_ok && book_ok) {
            ++r_.events_matched;
            r_.trades_matched += theirs.size();
            if (!diverged_[s]) {
                r_.trades_matched_before_divergence += theirs.size();
            }
            return;
        }

        (fills_ok ? r_.events_book_mismatch : r_.events_fill_mismatch) += 1;
        if (fills_ok) {
            r_.trades_matched += theirs.size(); // the fills were right; the book went wrong
        }
        diverged_[s] = true;

        MismatchClass c = MismatchClass::Other;
        const auto involves_iceberg = [&] {
            if (iceberg_.contains(e.order_id)) {
                return true;
            }
            for (const auto* list : {&theirs, &recorder_.fills}) {
                for (const Fill& f : *list) {
                    if (iceberg_.contains(f.buy) || iceberg_.contains(f.sell)) {
                        return true;
                    }
                }
            }
            return false;
        };
        if (oracle_.report().self_trade_events != self_trades_before) {
            c = MismatchClass::SelfTrade;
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
        if (examples_[ci] < kExamplesPerClass) {
            ++examples_[ci];
            r_.examples.push_back(std::string(to_string(c)) + " | " + format_time_of_day(e.time) + " " +
                                  day_.instruments.name(s) + " " + kind(e) + " " +
                                  std::to_string(e.order_id) + " " + to_string(e.side) + " " +
                                  std::to_string(e.qty) + "@" + std::to_string(e.price) +
                                  (fills_ok ? " | fills match, book differs"
                                            : " | ours: " + describe(recorder_.fills) +
                                                  " | NSE: " + describe(theirs)));
        }
        resync(s);
    }

    const Day& day_;
    MatchingRules rules_;
    OracleReplay oracle_;
    std::vector<Price> ticks_;
    std::unordered_map<OrderId, Jiffies> cancel_time_; // regular-market cancel records
    std::unordered_set<OrderId> self_trade_pending_;   // removed, cancel record not yet seen
    std::unordered_set<OrderId> nse_parties_;          // orders in NSE's trades for this event
    Jiffies now_ = 0;
    FillRecorder recorder_;
    std::vector<std::unique_ptr<OrderBook>> books_;
    std::unordered_map<OrderId, ParkedStop> parked_;
    std::unordered_set<OrderId> iceberg_;
    std::vector<bool> diverged_;
    std::vector<bool> traded_;
    std::array<std::size_t, static_cast<std::size_t>(MismatchClass::Count)> examples_{};
    MatchingReport r_;
};

} // namespace

MatchingReport run_matching(const Day& day, const std::vector<BhavRow>& bhavcopy,
                            const MatchingRules& rules) {
    return MatchingReplay(day, bhavcopy, rules).run();
}

} // namespace nse::replay
