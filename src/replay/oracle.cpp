#include "replay/oracle.hpp"

#include "replay/fnv.hpp"

#include "matching/event_recorder.hpp"
#include "matching/order_book.hpp"
#include "nse/parse.hpp"

#include <algorithm>
#include <functional>
#include <limits>
#include <memory>
#include <numeric>
#include <unordered_map>

// How Mode O works
// ================
//
// 1. Pre-open (09:00 - 09:08). Orders are only collected; nothing matches, so the
//    collection may be "crossed". Order events and NSE's auction trades are applied
//    in time order. After the auction, NSE logs a modify record for every unfilled
//    pre-open MARKET order, converting it to a limit order at the auction price
//    (docs/data-format.md). Those records are applied like any other modify.
//
// 2. Carry-over (09:15). Surviving pre-open orders move into the per-instrument
//    OrderBook in priority order. The books must not be crossed.
//
// 3. Regular market. Each NSE trade is attached to the order event that caused it:
//    the later of its two orders' most recent entry/modify (and never earlier than
//    the previous trade's event in that instrument, so stop-loss cascades stay with
//    the event that triggered them). The first fill comes up to 6 jiffies after its
//    cause and each further fill of a sweep 1 jiffy later, so timestamps alone can't
//    be used (docs/rules/trade-timestamps.md).
//
//    For each event: apply it (an entry or price-changing modify is held "in flight",
//    not yet in the book), apply the trades it caused, then place what is left:
//      limit                   -> into the book; if it would cross, see self-trade below
//      IOC                     -> parked until NSE's cancel record for it arrives
//      market                  -> parked (what NSE does with it is measured, not assumed)
//      untriggered stop-loss   -> parked until NSE repeats its entry record, which is
//                                 the trigger (docs/rules/stop-loss-trigger.md)
//
//    Self-trade prevention (docs/rules/self-trade-prevention.md): a limit remainder
//    that would cross only orders NSE cancels within 20 jiffies, with no trade, met
//    its own client's orders; those are removed and the order rests. Any other cross
//    is a failure.
//
// 4. The last jiffy of the order file (09:15:12.026) is dropped: the file is cut
//    inside it, so its events and their trades are incomplete. Later trades are
//    considered up to 20 jiffies past it, plus the tail of a sweep under way.
//
// F&O (docs/data-format.md). No pre-open, so steps 1-2 find nothing and the books start
// empty. Every order is named by (order number, contract): the legs of a 2-leg or 3-leg
// order share one number, each leg on its own contract, and each is replayed as its own
// IOC order; each 2-leg and 3-leg order is also checked against the multi-leg rule
// (docs/rules/multi-leg-orders.md). Spread orders are priced as the difference between
// their two legs and NSE matches them in a separate spread book, so they are kept out of
// the regular books.
// The disclosed-quantity field is not an iceberg slice in F&O and is ignored.

namespace nse::replay {

using namespace nse::data;

namespace {

constexpr Jiffies kMaxTradeLag = 20; // longest delay from an event to its first fill, or to
                                     // NSE's cancel record for an IOC remainder (jiffies)
constexpr std::size_t kMaxProblems = 25;
constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();

enum class Where : std::uint8_t { PreOpen, Book, Parked, Gone };
enum class Park : std::uint8_t {
    None,
    StopLoss,
    IocRemainder,
    MarketRemainder,
    SelfTrade,
    Refused,
    Spread, // an F&O spread-order leg: never in the regular books
};

struct OrderState {
    SymbolId symbol = 0;
    Side side = Side::Buy;
    Where where = Where::Gone;
    Park park = Park::None;
    Price price = 0; // while PreOpen or Parked; in the book, the book holds it
    Qty qty = 0;     // while PreOpen or Parked
    bool market = false;
    bool referenced = false;  // a parked market remainder was used again later
    Jiffies priority_time = 0; // pre-open priority, for carry-over order
    Jiffies parked_at = 0;
    bool triggered = false; // a stop-loss that has triggered is an ordinary limit order
    Qty disclosed = 0;      // disclosed quantity from the latest entry/modify (0 = all shown)
    Qty visible = 0;        // in the book: what is shown now (docs/rules/disclosed-quantity.md)
    Combination combination = Combination::None; // F&O: from the entry record
};

struct InFlight {
    bool active = false;
    OrderId id = 0;
    Side side = Side::Buy;
    Qty qty = 0;
    bool traded = false;
    Qty slice = 0; // iceberg: the slice it would show if it rested now (0 = not an iceberg)
};

std::uint64_t mix(std::uint64_t h, std::uint64_t value) { return fnv_mix(h, value); }

class Oracle {
public:
    // Not copyable or movable: the books hold a reference to listener_.
    Oracle(const Oracle&) = delete;
    Oracle& operator=(const Oracle&) = delete;

    Oracle(const Day& day, const std::vector<BhavRow>& bhav, const OracleRules& rules = {})
        : day_(day), rules_(rules), fo_(day.segment == Segment::Fo), lots_(infer_lot_sizes(day)) {
        const auto ticks = infer_tick_sizes(day);
        books_.reserve(day.instruments.size());
        for (std::size_t s = 0; s < day.instruments.size(); ++s) {
            books_.push_back(std::make_unique<OrderBook>(listener_, ticks[s]));
        }
        auction_price_.assign(day.instruments.size(), 0);
        ltp_.assign(day.instruments.size(), 0);
        prev_close_.assign(day.instruments.size(), 0);
        for (const BhavRow& row : bhav) {
            if (const auto id = day.instruments.find(row.symbol, row.series)) {
                prev_close_[*id] = row.prev_close;
            }
        }
        orders_.reserve(day.orders.size());
    }

    // Pre-open, auction, carry-over and trade attribution; ends at 09:15:00.
    void open() {
        pre_open();
        carry_over();
        group_trades();
        for (const std::size_t k : trades_at_open_) {
            InFlight none;
            apply_trade(day_.trades[k], none);
        }
        for (std::size_t i = 0; i < day_.orders.size(); ++i) {
            const OrderEvent& e = day_.orders[i];
            if (e.session != Session::Regular) {
                continue;
            }
            if (e.time >= r_.window_end) {
                ++r_.rm_events_final_jiffy;
                continue;
            }
            regular_events_.push_back(i);
        }
    }

    // One regular-market order event (an index into day.orders) and the trades it caused.
    void step(std::size_t index) {
        ++r_.rm_events;
        regular_event(index);
    }

    OracleReport finish() {
        finish_day();
        return r_;
    }

    OracleReport run() {
        open();
        for (const std::size_t i : regular_events_) {
            step(i);
        }
        return finish();
    }

    const std::vector<std::size_t>& regular_events() const { return regular_events_; }
    const std::vector<std::size_t>& trades_of(std::size_t index) const {
        static const std::vector<std::size_t> kEmpty;
        const auto it = groups_.find(index);
        return it == groups_.end() ? kEmpty : it->second;
    }
    const OrderBook& book(SymbolId s) const { return *books_[s]; }
    OrderSlice slice(OrderId id, SymbolId symbol) const {
        const auto it = orders_.find({id, symbol});
        if (it == orders_.end() || it->second.where != Where::Book) {
            return {};
        }
        return {it->second.disclosed, it->second.visible};
    }
    const OracleReport& report() const { return r_; }

private:
    // ------------------------------------------------------------------ helpers

    void problem(Jiffies time, SymbolId symbol, const std::string& what) {
        if (r_.problems.size() < kMaxProblems) {
            r_.problems.push_back(format_time_of_day(time) + " " + day_.instruments.name(symbol) +
                                  ": " + what);
        }
    }

    OrderState* live(OrderId id, SymbolId symbol) {
        const auto it = orders_.find({id, symbol});
        if (it == orders_.end() || it->second.where == Where::Gone) {
            return nullptr;
        }
        return &it->second;
    }

    std::uint64_t hash_books(std::size_t& resting) const {
        std::uint64_t h = kFnvOffset;
        resting = 0;
        for (std::size_t s = 0; s < books_.size(); ++s) {
            for (const RestingOrder& o : books_[s]->snapshot()) {
                h = mix(h, s);
                h = mix(h, static_cast<std::uint64_t>(o.side));
                h = mix(h, static_cast<std::uint64_t>(o.price));
                h = mix(h, o.id);
                h = mix(h, static_cast<std::uint64_t>(o.qty));
                ++resting;
            }
        }
        return h;
    }

    // Resting orders on the other side that an order at `price` would trade with.
    static std::vector<RestingOrder> crossing(const OrderBook& book, Side side, Price price) {
        std::vector<RestingOrder> out;
        for (const RestingOrder& o : book.snapshot()) {
            if (o.side != side &&
                (side == Side::Buy ? o.price <= price : o.price >= price)) {
                out.push_back(o);
            }
        }
        return out;
    }

    static std::string crossing_ids(const OrderBook& book, Side side, Price price) {
        std::string s;
        for (const RestingOrder& o : crossing(book, side, price)) {
            s += " " + std::to_string(o.id) + " (" + std::to_string(o.qty) + "@" +
                 std::to_string(o.price) + ")";
        }
        return s;
    }

    // Self-trade prevention (docs/rules/self-trade-prevention.md). An order that
    // would trade only with orders NSE cancels within kMaxTradeLag of its arrival,
    // with no trade logged, met the same client's orders: NSE cancelled the resting
    // ones. Those are taken out of the book now and wait for their cancel records.
    // If any crossed order is not cancelled that way, it is a real failure.
    bool self_trade_prevented(SymbolId symbol, Side side, Price price, Jiffies time) {
        OrderBook& book = *books_[symbol];
        const std::vector<RestingOrder> hit = crossing(book, side, price);
        for (const RestingOrder& o : hit) {
            const auto it = cancel_time_.find({o.id, symbol});
            if (it == cancel_time_.end() || it->second < time || it->second > time + kMaxTradeLag) {
                return false;
            }
        }
        ++r_.self_trade_events;
        for (const RestingOrder& o : hit) {
            book.remove_resting(o.id);
            OrderState& p = orders_[{o.id, symbol}];
            p.where = Where::Parked;
            p.park = Park::SelfTrade;
            p.price = o.price;
            p.qty = o.qty;
            p.parked_at = time;
            ++r_.self_trade_cancels;
            r_.max_self_trade_lag =
                std::max(r_.max_self_trade_lag, cancel_time_[{o.id, symbol}] - time);
        }
        return true;
    }

    static std::size_t orders_at(const OrderBook& book, Side side, Price price) {
        std::size_t n = 0;
        for (const RestingOrder& o : book.snapshot()) {
            n += o.side == side && o.price == price;
        }
        return n;
    }

    // Puts a limit remainder into its book. Refusals are failures, and the order is
    // parked so later events for it are still recognised.
    void insert(OrderId id, OrderState& st, Price price, Qty qty, Jiffies time,
                Qty slice = 0, bool may_self_trade = true) {
        OrderBook& book = *books_[st.symbol];
        const auto result = book.insert_resting(id, st.side, price, qty);
        if (result == OrderBook::OracleResult::Ok) {
            st.where = Where::Book;
            st.park = Park::None;
            st.visible = iceberg::shown(slice > 0 ? slice : st.disclosed, qty);
            return;
        }
        if (result == OrderBook::OracleResult::WouldCross && may_self_trade &&
            self_trade_prevented(st.symbol, st.side, price, time)) {
            insert(id, st, price, qty, time, slice, false);
            return;
        }
        if (result == OrderBook::OracleResult::WouldCross) {
            ++r_.crossed;
            problem(time, st.symbol,
                    "order " + std::to_string(id) + " " + to_string(st.side) + " " +
                        std::to_string(qty) + "@" + std::to_string(price) +
                        " would cross the book, against" + crossing_ids(book, st.side, price));
        } else {
            ++r_.insert_refused;
            problem(time, st.symbol,
                    "order " + std::to_string(id) + " refused by the book (code " +
                        std::to_string(static_cast<int>(result)) + ")");
        }
        st.where = Where::Parked;
        st.park = Park::Refused;
        st.price = price;
        st.qty = qty;
    }

    // -------------------------------------------------------------- pre-open

    void pre_open_event(const OrderEvent& e) {
        ++r_.po_events;
        OrderState* st = live(e.order_id, e.symbol);
        switch (e.activity) {
        case Activity::Entry:
            if (st != nullptr) {
                ++r_.unknown_order_events;
                problem(e.time, e.symbol, "entry for an order that is already live: " + std::to_string(e.order_id));
                return;
            }
            orders_[{e.order_id, e.symbol}] = OrderState{e.symbol, e.side, Where::PreOpen,
                                                         Park::None, e.price, e.qty, e.market,
                                                         false, e.time, 0, false};
            return;
        case Activity::Modify:
            if (st == nullptr || st->where != Where::PreOpen) {
                ++r_.unknown_order_events;
                problem(e.time, e.symbol, "pre-open modify of unknown order");
                return;
            }
            if (st->market && !e.market) {
                ++r_.po_conversions;
            }
            if (e.price != st->price || e.qty > st->qty) {
                st->priority_time = e.time;
            }
            st->price = e.price;
            st->qty = e.qty;
            st->market = e.market;
            return;
        case Activity::Cancel:
            if (st == nullptr || st->where != Where::PreOpen) {
                ++r_.unknown_order_events;
                problem(e.time, e.symbol, "pre-open cancel of unknown order");
                return;
            }
            st->where = Where::Gone;
            return;
        }
    }

    void auction_trade(const TradeEvent& t) {
        ++r_.po_auction_trades;
        auction_price_[t.symbol] = t.price;
        for (const auto& [party, side] : {std::pair{t.buy_id, Side::Buy}, std::pair{t.sell_id, Side::Sell}}) {
            OrderState* st = live(party, t.symbol);
            if (st == nullptr || st->where != Where::PreOpen) {
                ++r_.unknown_trade_parties;
                problem(t.time, t.symbol, "auction trade with unknown order " + std::to_string(party));
                continue;
            }
            if (st->side != side) {
                ++r_.wrong_side;
            }
            if (t.qty > st->qty) {
                ++r_.overfills;
                problem(t.time, t.symbol, "auction fill larger than order " + std::to_string(party));
                st->qty = 0;
            } else {
                st->qty -= t.qty;
            }
            if (st->qty == 0) {
                st->where = Where::Gone;
            }
        }
    }

    void pre_open() {
        std::size_t i = 0;
        std::size_t k = 0;
        const auto next_order = [&] {
            while (i < day_.orders.size() && day_.orders[i].session != Session::PreOpen) {
                ++i;
            }
        };
        const auto next_trade = [&] {
            while (k < day_.trades.size() && day_.trades[k].session != Session::PreOpen) {
                ++k;
            }
        };
        next_order();
        next_trade();
        while (i < day_.orders.size() || k < day_.trades.size()) {
            const bool take_trade = k < day_.trades.size() &&
                                    (i >= day_.orders.size() || day_.trades[k].time < day_.orders[i].time);
            if (take_trade) {
                auction_trade(day_.trades[k++]);
                next_trade();
            } else {
                pre_open_event(day_.orders[i++]);
                next_order();
            }
        }
    }

    void carry_over() {
        std::vector<std::vector<std::pair<Jiffies, OrderId>>> by_symbol(books_.size());
        for (const auto& [key, st] : orders_) {
            if (st.where == Where::PreOpen) {
                by_symbol[st.symbol].emplace_back(st.priority_time, key.id);
            }
        }
        for (std::size_t s = 0; s < by_symbol.size(); ++s) {
            auto& list = by_symbol[s];
            std::sort(list.begin(), list.end());
            for (const auto& [time, id] : list) {
                OrderState& st = orders_[{id, static_cast<SymbolId>(s)}];
                Price price = st.price;
                if (st.market) {
                    // Never converted by a modify record (no auction in this instrument).
                    // NSE's FAQ: such market orders move to the normal market at the
                    // previous close.
                    ++r_.carried_still_market;
                    price = auction_price_[s] != 0 ? auction_price_[s] : prev_close_[s];
                }
                ++r_.carried_orders;
                const std::size_t refused_before = r_.crossed + r_.insert_refused;
                insert(id, st, price, st.qty, time, 0, false);
                if (r_.crossed + r_.insert_refused != refused_before) {
                    ++r_.carry_refused;
                }
            }
        }
        r_.book_hash_at_open = hash_books(r_.resting_orders_at_open);
        hash_each_book(r_.book_hash_at_open_by_instrument, r_.resting_at_open_by_instrument);
    }

    // One FNV-1a hash per book: (side, price, id, qty) of every resting order, in priority
    // order (tests/golden/README.md).
    void hash_each_book(std::vector<std::uint64_t>& hashes, std::vector<std::size_t>& resting) const {
        hashes.clear();
        resting.clear();
        for (std::size_t s = 0; s < books_.size(); ++s) {
            std::uint64_t h = kFnvOffset;
            const std::vector<RestingOrder> book = books_[s]->snapshot();
            for (const RestingOrder& o : book) {
                for (const std::uint64_t v : {static_cast<std::uint64_t>(o.side), static_cast<std::uint64_t>(o.price),
                                              o.id, static_cast<std::uint64_t>(o.qty)}) {
                    h = fnv_mix(h, v);
                }
            }
            hashes.push_back(h);
            resting.push_back(book.size());
        }
    }

    // ---------------------------------------------------------- regular market

    void group_trades() {
        for (const OrderEvent& o : day_.orders) {
            if (o.session == Session::Regular) {
                r_.window_end = std::max(r_.window_end, o.time);
                if (o.activity == Activity::Cancel) {
                    cancel_time_.emplace(OrderKey{o.order_id, o.symbol}, o.time);
                }
            }
        }
        // Entry and modify events per order, in time order (index into day_.orders).
        std::unordered_map<OrderKey, std::vector<std::size_t>, OrderKeyHash> events;
        events.reserve(day_.orders.size());
        for (std::size_t i = 0; i < day_.orders.size(); ++i) {
            const OrderEvent& o = day_.orders[i];
            if (o.activity != Activity::Cancel) {
                events[{o.order_id, o.symbol}].push_back(i);
            }
        }
        // A trade names its two orders' numbers and its own contract.
        const auto last_event_at = [&](OrderKey key, Jiffies time) -> std::size_t {
            const auto it = events.find(key);
            if (it == events.end()) {
                return kNone;
            }
            const auto& list = it->second;
            const auto pos = std::upper_bound(list.begin(), list.end(), time,
                                              [&](Jiffies t, std::size_t idx) {
                                                  return t < day_.orders[idx].time;
                                              });
            return pos == list.begin() ? kNone : *(pos - 1);
        };

        // The trade file runs on long after the order file is cut, so only trades up to
        // window_end + kMaxTradeLag are considered, plus the tail of a sweep already
        // under way: NSE stamps each successive fill of one aggressive order 1 jiffy
        // later, so a big sweep can run on for hundreds of jiffies.
        std::vector<std::size_t> last_attach(books_.size(), kNone);
        std::vector<Jiffies> last_trade_time(books_.size(), 0);
        for (std::size_t k = 0; k < day_.trades.size(); ++k) {
            const TradeEvent& t = day_.trades[k];
            if (t.session != Session::Regular) {
                continue;
            }
            if (t.time > r_.window_end + kMaxTradeLag) {
                const std::size_t prev = last_attach[t.symbol];
                const bool sweep_tail = prev != kNone && t.time <= last_trade_time[t.symbol] + 2 &&
                                        (t.buy_id == day_.orders[prev].order_id ||
                                         t.sell_id == day_.orders[prev].order_id);
                if (!sweep_tail) {
                    continue;
                }
                ++r_.rm_trades_sweep_tail;
            }
            last_trade_time[t.symbol] = t.time;
            ++r_.rm_trades_considered;
            const std::size_t b = last_event_at({t.buy_id, t.symbol}, t.time);
            const std::size_t s = last_event_at({t.sell_id, t.symbol}, t.time);
            if (b == kNone || s == kNone) {
                if (t.time >= r_.window_end) {
                    ++r_.rm_trades_boundary;
                } else {
                    ++r_.unknown_trade_parties;
                    problem(t.time, t.symbol, "trade with an order that has no earlier event");
                }
                continue;
            }
            std::size_t attach = std::max(b, s);
            if (last_attach[t.symbol] != kNone) {
                attach = std::max(attach, last_attach[t.symbol]);
            }
            last_attach[t.symbol] = attach;
            const OrderEvent& cause = day_.orders[attach];
            if (cause.time >= r_.window_end) {
                ++r_.rm_trades_boundary;
                continue;
            }
            if (cause.session == Session::PreOpen) {
                ++r_.rm_trades_at_open;
                trades_at_open_.push_back(k);
                continue;
            }
            std::vector<std::size_t>& group = groups_[attach];
            if (group.empty()) {
                r_.max_first_fill_lag = std::max(r_.max_first_fill_lag, t.time - cause.time);
            }
            r_.max_trade_lag = std::max(r_.max_trade_lag, t.time - cause.time);
            group.push_back(k);
        }
    }

    bool counter_orders_left(const OrderState& st) const {
        const OrderBook& book = *books_[st.symbol];
        return st.side == Side::Buy ? book.best_ask().has_value() : book.best_bid().has_value();
    }

    // Where a market remainder rests: the best price on its own side, else the last
    // traded price.
    Price passive_price(const OrderState& st) const {
        const OrderBook& book = *books_[st.symbol];
        if (const auto best = st.side == Side::Buy ? book.best_bid() : book.best_ask()) {
            return *best;
        }
        const SymbolId s = st.symbol;
        return ltp_[s] != 0 ? ltp_[s] : auction_price_[s] != 0 ? auction_price_[s] : prev_close_[s];
    }

    void apply_trade(const TradeEvent& t, InFlight& x) {
        ++r_.rm_trades_applied;
        ltp_[t.symbol] = t.price;
        for (const auto& [party, side] : {std::pair{t.buy_id, Side::Buy}, std::pair{t.sell_id, Side::Sell}}) {
            if (x.active && party == x.id) {
                if (x.side != side) {
                    ++r_.wrong_side;
                }
                x.qty -= t.qty;
                x.traded = true;
                if (x.slice > 0) {
                    x.slice = iceberg::slice_after_fill(orders_[{x.id, t.symbol}].disclosed,
                                                        x.slice, t.qty);
                }
                if (x.qty < 0) {
                    ++r_.overfills;
                    problem(t.time, t.symbol, "incoming order " + std::to_string(party) + " overfilled");
                    x.qty = 0;
                }
                continue;
            }
            OrderState* st = live(party, t.symbol);
            if (st == nullptr || st->where == Where::PreOpen) {
                ++r_.unknown_trade_parties;
                problem(t.time, t.symbol, "trade with an order that isn't live: " + std::to_string(party));
                continue;
            }
            if (st->side != side) {
                ++r_.wrong_side;
            }
            if (st->where == Where::Book) {
                OrderBook& book = *books_[st->symbol];
                const RestingOrder cur = *book.find(party);
                if (cur.price != t.price) {
                    ++r_.resting_price_mismatches;
                    problem(t.time, t.symbol,
                            "resting order " + std::to_string(party) + " is at " +
                                std::to_string(cur.price) + " but traded at " + std::to_string(t.price));
                }
                r_.iceberg_fills += st->visible < cur.qty;
                if (book.reduce_resting(party, t.qty) == OrderBook::OracleResult::ExceedsQty) {
                    ++r_.overfills;
                    problem(t.time, t.symbol, "resting order " + std::to_string(party) + " overfilled");
                    book.remove_resting(party);
                }
                if (!book.contains(party)) {
                    st->where = Where::Gone;
                    continue;
                }
                // A fill takes from the shown slice; when the slice is used up the next
                // one is shown at the back of the price queue (docs/rules/disclosed-quantity.md).
                // Only an order alone at its price can take a fill bigger than its slice,
                // and then the next slice is a full one: the extra does not carry over.
                const Qty after = book.find(party)->qty;
                bool replenished = false;
                if (t.qty >= st->visible) {
                    if (t.qty > st->visible && orders_at(book, st->side, cur.price) == 1) {
                        ++r_.fills_over_visible_alone;
                    } else if (t.qty > st->visible) {
                        ++r_.fills_over_visible;
                        problem(t.time, t.symbol,
                                "fill of " + std::to_string(t.qty) + " is bigger than the shown slice (" +
                                    std::to_string(st->visible) + ") of " + std::to_string(party) +
                                    " while other orders wait at its price");
                    }
                    st->visible = iceberg::shown(
                        iceberg::slice_after_fill(st->disclosed, st->visible, t.qty), after);
                    ++r_.iceberg_replenishments;
                    replenished = true;
                } else {
                    st->visible -= t.qty;
                }
                if (replenished && rules_.iceberg_requeue) {
                    book.remove_resting(party);
                    book.insert_resting(party, st->side, cur.price, after);
                }
                continue;
            }
            // Parked: a stop-loss being triggered, or a parked remainder trading.
            if (st->park == Park::MarketRemainder && !st->referenced) {
                st->referenced = true;
                ++r_.market_remainders_referenced;
            }
            r_.spread_fills += st->park == Park::Spread;
            st->qty -= t.qty;
            if (st->qty < 0) {
                ++r_.overfills;
                st->qty = 0;
            }
            touched_.push_back({party, t.symbol});
        }
    }

    // The multi-leg rule (docs/rules/multi-leg-orders.md), checked at an order's first leg
    // against NSE's fills of all its legs. The legs' entry records come back to back in
    // one jiffy (4,714 of 4,714 orders in the sample) and each leg is on its own contract,
    // so the books seen here are the books each leg met. Worked out here on its own, from
    // the oracle's books, not with the engine's multi_leg_units.
    void check_multi_leg(std::size_t index) {
        const OrderEvent& first = day_.orders[index];
        const auto leg_entry = [&](const OrderEvent& o) {
            return o.order_id == first.order_id && o.activity == Activity::Entry && o.time == first.time &&
                   (o.combination == Combination::TwoLeg || o.combination == Combination::ThreeLeg);
        };
        if (index > 0 && leg_entry(day_.orders[index - 1])) {
            return; // not the first leg
        }
        struct LegFacts {
            Qty qty = 0;
            Qty can = 0;    // what its book could fill at its limit, at most its quantity
            Qty traded = 0; // what NSE's trades give it
        };
        std::vector<LegFacts> legs;
        Qty g = 0;
        Qty lot = 0;
        for (std::size_t j = index; j < day_.orders.size() && leg_entry(day_.orders[j]); ++j) {
            const OrderEvent& o = day_.orders[j];
            LegFacts f;
            f.qty = o.qty;
            for (const RestingOrder& r : crossing(*books_[o.symbol], o.side, o.price)) {
                f.can += r.qty;
            }
            f.can = std::min(f.can, o.qty);
            if (const auto it = groups_.find(j); it != groups_.end()) {
                for (const std::size_t k : it->second) {
                    const TradeEvent& t = day_.trades[k];
                    f.traded += t.buy_id == o.order_id || t.sell_id == o.order_id ? t.qty : 0;
                }
            }
            legs.push_back(f);
            g = std::gcd(g, o.qty);
            lot = std::gcd(lot, lots_[o.symbol]);
        }
        ++r_.multi_leg_orders;
        // One unit: each leg's share of the ratio, times one lot; without lots, one share.
        const Qty units = lot > 0 && g % lot == 0 ? g / lot : 0;
        Qty done = units;
        Qty done_shares = g;
        for (const LegFacts& f : legs) {
            done = units > 0 ? std::min(done, f.can / (f.qty / units)) : 0;
            done_shares = g > 0 ? std::min(done_shares, f.can / (f.qty / g)) : 0;
        }
        bool fits = true;
        bool lot_decided = false;
        bool not_independent = false;
        for (const LegFacts& f : legs) {
            const Qty expect = units > 0 ? done * (f.qty / units) : 0;
            fits = fits && f.traded == expect;
            lot_decided = lot_decided || (g > 0 && done_shares * (f.qty / g) != expect);
            not_independent = not_independent || f.can > f.traded;
        }
        r_.multi_leg_full += units > 0 && done == units && fits;
        r_.multi_leg_partial += done > 0 && done < units && fits;
        r_.multi_leg_not_independent += not_independent && fits;
        r_.multi_leg_lot_decided += lot_decided && fits;
        if (!fits) {
            ++r_.multi_leg_rule_failures;
            problem(first.time, first.symbol,
                    "note: multi-leg order " + std::to_string(first.order_id) +
                        " traded other quantities than the multi-leg rule gives");
        }
    }

    void regular_event(std::size_t index) {
        const OrderEvent& e = day_.orders[index];
        if (fo_ && e.activity == Activity::Entry &&
            (e.combination == Combination::TwoLeg || e.combination == Combination::ThreeLeg)) {
            check_multi_leg(index);
        }
        OrderBook& book = *books_[e.symbol];
        const auto group_it = groups_.find(index);
        static const std::vector<std::size_t> kEmpty;
        const std::vector<std::size_t>& group = group_it == groups_.end() ? kEmpty : group_it->second;

        InFlight x;
        const OrderKey key{e.order_id, e.symbol};
        OrderState* st = live(e.order_id, e.symbol);
        // F&O's disclosed-quantity field is 0 or the whole quantity, never a slice
        // (docs/data-format.md), so only CM applies the iceberg rules.
        const Qty disclosed = fo_ ? 0 : e.disclosed;
        switch (e.activity) {
        case Activity::Entry:
            if (st != nullptr && st->where == Where::Parked && st->park == Park::StopLoss &&
                st->side == e.side) {
                // NSE logs a stop-loss trigger by repeating the order's entry record
                // (docs/rules/stop-loss-trigger.md). From here it is a live limit order.
                ++r_.stop_loss_trigger_records;
                st->where = Where::Gone; // in flight until placed below
                st->triggered = true;
                x = InFlight{true, e.order_id, e.side, st->qty, false, st->disclosed};
                break;
            }
            if (st != nullptr) {
                ++r_.unknown_order_events;
                problem(e.time, e.symbol,
                        "entry for an order that is already live: " + std::to_string(e.order_id));
                break;
            }
            {
                OrderState& me = orders_[key];
                me = OrderState{e.symbol, e.side, Where::Gone, Park::None,
                                e.price, e.qty, e.market, false, e.time, 0, false};
                me.disclosed = disclosed;
                me.combination = e.combination;
                if (e.combination == Combination::Spread) {
                    ++r_.spread_records;
                    me.where = Where::Parked;
                    me.park = Park::Spread;
                    break;
                }
                r_.multi_leg_entries += e.combination == Combination::TwoLeg ||
                                        e.combination == Combination::ThreeLeg;
            }
            x = InFlight{true, e.order_id, e.side, e.qty, false, disclosed};
            break;
        case Activity::Modify: {
            if (st == nullptr || st->where == Where::PreOpen) {
                ++r_.unknown_order_events;
                problem(e.time, e.symbol, "modify of an order that isn't live: " + std::to_string(e.order_id));
                break;
            }
            if (st->park == Park::Spread) {
                ++r_.spread_records; // stays out of the books
                st->price = e.price;
                st->qty = e.qty;
                break;
            }
            // A resting iceberg modified with the same disclosed quantity keeps what is
            // left of its slice, even if it loses its place; otherwise a full slice.
            const bool keeps_slice = st->where == Where::Book &&
                                     st->visible < book.find(e.order_id)->qty &&
                                     disclosed > 0 && disclosed < e.qty &&
                                     disclosed == st->disclosed;
            const Qty slice = keeps_slice ? st->visible : disclosed;
            st->disclosed = disclosed;
            const bool in_group = std::any_of(group.begin(), group.end(), [&](std::size_t k) {
                return day_.trades[k].buy_id == e.order_id || day_.trades[k].sell_id == e.order_id;
            });
            if (st->where == Where::Book && !in_group && !e.market) {
                const RestingOrder cur = *book.find(e.order_id);
                if (cur.price == e.price && e.qty <= cur.qty) {
                    book.modify(e.order_id, e.price, e.qty); // keeps priority, can't cross
                    st->visible = disclosed > 0 && disclosed < e.qty
                                      ? std::min(st->visible, disclosed)
                                      : e.qty;
                    break;
                }
            }
            if (st->where == Where::Book) {
                book.remove_resting(e.order_id);
            } else if (st->park == Park::MarketRemainder && !st->referenced) {
                st->referenced = true;
                ++r_.market_remainders_referenced;
            }
            st->where = Where::Gone; // in flight until placed below
            x = InFlight{true, e.order_id, e.side, e.qty, false, slice};
            break;
        }
        case Activity::Cancel:
            if (st == nullptr || st->where == Where::PreOpen) {
                ++r_.unknown_order_events;
                problem(e.time, e.symbol, "cancel of an order that isn't live: " + std::to_string(e.order_id));
                break;
            }
            r_.spread_records += st->park == Park::Spread;
            if (st->where == Where::Book) {
                book.remove_resting(e.order_id);
            } else if (st->park == Park::IocRemainder) {
                ++r_.ioc_remainders_cancelled;
            } else if (st->park == Park::MarketRemainder && !st->referenced) {
                st->referenced = true;
                ++r_.market_remainders_referenced;
            }
            st->where = Where::Gone;
            break;
        }

        touched_.clear();
        for (const std::size_t k : group) {
            apply_trade(day_.trades[k], x);
        }

        if (x.active) {
            OrderState& me = orders_[key];
            me.price = e.price;
            me.market = e.market;
            if (x.qty == 0) {
                me.where = Where::Gone;
            } else if (e.stop_loss && !me.triggered && !x.traded) {
                me.where = Where::Parked;
                me.park = Park::StopLoss;
                me.qty = x.qty;
                me.parked_at = e.time;
                r_.stop_loss_parked += e.activity == Activity::Entry;
            } else if (e.ioc) {
                me.where = Where::Parked;
                me.park = Park::IocRemainder;
                me.qty = x.qty;
                me.parked_at = e.time;
                ++r_.ioc_remainders;
                const bool leg = me.combination == Combination::TwoLeg ||
                                 me.combination == Combination::ThreeLeg;
                // NSE stopped the IOC while orders it could still trade with were left.
                // If NSE cancels all of them within moments, that is self-trade prevention
                // cancelling the resting side; if not, the incoming order was the one
                // cancelled (docs/rules/self-trade-prevention.md). A multi-leg order's leg
                // is counted apart: all-or-none can stop a leg its own book could fill.
                if (!e.market && e.price != 0) {
                    const std::vector<RestingOrder> left = crossing(*books_[me.symbol], me.side, e.price);
                    const bool all_cancelled_soon = std::all_of(left.begin(), left.end(), [&](const RestingOrder& o) {
                        const auto c = cancel_time_.find({o.id, me.symbol});
                        return c != cancel_time_.end() && c->second >= e.time && c->second <= e.time + kMaxTradeLag;
                    });
                    if (!left.empty() && leg) {
                        ++r_.legs_stopped_crossing;
                    } else if (!left.empty() && all_cancelled_soon) {
                        ++r_.ioc_stopped_resting_cancelled;
                    } else if (!left.empty()) {
                        ++r_.ioc_stopped_incoming_cancelled;
                        problem(e.time, e.symbol,
                                "note: IOC " + std::to_string(x.id) + " stopped with " + std::to_string(x.qty) +
                                    " left; the orders it could still trade with stay in the book");
                    }
                }
            } else if ((e.market || e.price == 0) && !counter_orders_left(me)) {
                // Rests at the best price on its own side, or the last traded price if
                // the book is empty, in time priority (docs/rules/market-price-protection.md).
                ++r_.market_remainders_rested;
                insert(x.id, me, passive_price(me), x.qty, e.time, x.slice);
            } else if (e.market || e.price == 0) {
                // Counter orders are left beyond the protection band: NSE cancels the rest.
                me.where = Where::Parked;
                me.park = Park::MarketRemainder;
                me.qty = x.qty;
                me.parked_at = e.time;
                me.referenced = false;
                ++r_.market_remainders;
            } else {
                insert(x.id, me, e.price, x.qty, e.time, x.slice);
            }
        }

        // Parked orders that traded as the resting side: a triggered stop-loss now
        // rests at its limit price; anything fully filled is finished.
        for (const OrderKey& k : touched_) {
            OrderState& p = orders_[k];
            if (p.where != Where::Parked) {
                continue;
            }
            if (p.qty == 0) {
                p.where = Where::Gone;
            } else if (p.park == Park::StopLoss && p.price > 0) {
                ++r_.stop_loss_activated;
                p.triggered = true;
                insert(k.id, p, p.price, p.qty, e.time);
            }
        }
    }

    void finish_day() {
        for (const auto& [key, st] : orders_) {
            if (st.where != Where::Parked) {
                continue;
            }
            ++r_.parked_at_end;
            // An IOC remainder whose cancel record would fall after the cut is a boundary
            // effect, not a failure.
            if (st.park == Park::IocRemainder && st.parked_at < r_.window_end - kMaxTradeLag) {
                ++r_.ioc_unresolved;
                problem(st.parked_at, st.symbol, "IOC remainder of order " +
                                                     std::to_string(key.id) + " never cancelled");
            }
        }
        r_.book_hash_at_end = hash_books(r_.resting_orders_at_end);
        hash_each_book(r_.book_hash_at_end_by_instrument, r_.resting_at_end_by_instrument);
    }

    const Day& day_;
    OracleRules rules_;
    bool fo_; // the F&O segment
    std::vector<Qty> lots_; // per instrument (1 in CM)
    OracleReport r_;
    NullListener listener_;
    std::vector<std::unique_ptr<OrderBook>> books_;
    std::unordered_map<OrderKey, OrderState, OrderKeyHash> orders_;
    std::vector<Price> auction_price_;
    std::vector<Price> ltp_; // last regular-market trade price
    std::vector<Price> prev_close_;
    std::unordered_map<std::size_t, std::vector<std::size_t>> groups_;
    std::vector<std::size_t> trades_at_open_;
    std::vector<OrderKey> touched_;
    std::unordered_map<OrderKey, Jiffies, OrderKeyHash> cancel_time_; // regular-market cancels
    std::vector<std::size_t> regular_events_;          // replayed, in order (final jiffy excluded)
};

} // namespace

OracleReport run_oracle(const Day& day, const std::vector<BhavRow>& bhavcopy, const OracleRules& rules) {
    return Oracle(day, bhavcopy, rules).run();
}

struct OracleReplay::Impl {
    Impl(const Day& day, const std::vector<BhavRow>& bhavcopy, const OracleRules& rules)
        : oracle(day, bhavcopy, rules) {}
    Oracle oracle; // built in place: it must never move
};

OracleReplay::OracleReplay(const Day& day, const std::vector<BhavRow>& bhavcopy, const OracleRules& rules)
    : impl_(std::make_unique<Impl>(day, bhavcopy, rules)) {}
OracleReplay::~OracleReplay() = default;
void OracleReplay::open() { impl_->oracle.open(); }
const std::vector<std::size_t>& OracleReplay::regular_events() const {
    return impl_->oracle.regular_events();
}
void OracleReplay::step(std::size_t event_index) { impl_->oracle.step(event_index); }
const std::vector<std::size_t>& OracleReplay::trades_of(std::size_t event_index) const {
    return impl_->oracle.trades_of(event_index);
}
const OrderBook& OracleReplay::book(SymbolId symbol) const { return impl_->oracle.book(symbol); }
OrderSlice OracleReplay::slice(OrderId id, SymbolId symbol) const {
    return impl_->oracle.slice(id, symbol);
}
const OracleReport& OracleReplay::report() const { return impl_->oracle.report(); }
OracleReport OracleReplay::finish() { return impl_->oracle.finish(); }

} // namespace nse::replay
