// nse_stats --segment fo: facts about NSE's F&O sample that Stage 5 depends on.
// Output is derived counts only (no raw records), so it can be committed.
// Percentages are truncated, never rounded up.

#include "nse_stats_fo.hpp"

#include "nse/day.hpp"
#include "nse/parse.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using namespace nse;
using namespace nse::data;

namespace {

void heading(const char* title) { std::printf("\n== %s\n", title); }

// "12.3%" truncated to one decimal.
std::string pct(std::size_t part, std::size_t whole) {
    if (whole == 0) {
        return "-";
    }
    const std::size_t tenths = part * 1000 / whole;
    return std::to_string(tenths / 10) + '.' + std::to_string(tenths % 10) + '%';
}

const char* combination_name(Combination c) {
    switch (c) {
    case Combination::None: return "plain";
    case Combination::TwoLeg: return "2-leg";
    case Combination::ThreeLeg: return "3-leg";
    case Combination::Spread: return "spread";
    }
    return "?";
}

bool is_future(const Contract& c) { return c.instrument.starts_with("FUT"); }

using Lifecycle = std::vector<const OrderEvent*>;

} // namespace

int run_fo_stats(const fs::path& data_dir) {
    const DataFiles paths = find_data_files(data_dir, Segment::Fo);
    const auto t0 = std::chrono::steady_clock::now();
    const Day day = load_day(paths.orders, paths.trades, Segment::Fo);
    const auto t1 = std::chrono::steady_clock::now();
    const double load_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const auto contract = [&day](SymbolId s) -> const Contract& { return day.contracts.at(s); };

    // ------------------------------------------------------------------
    heading("Files");
    std::printf("order lines: %zu (%zu NSE test-symbol lines skipped)\n", day.counts.order_lines,
                day.counts.order_lines_test);
    std::printf("trade lines: %zu (%zu NSE test-symbol lines skipped)\n", day.counts.trade_lines,
                day.counts.trade_lines_test);
    std::printf("parse + load time: %.0f ms (text files, both together)\n", load_ms);

    // ------------------------------------------------------------------
    heading("Sessions and time windows");
    std::size_t po_orders = 0, po_trades = 0;
    for (const OrderEvent& o : day.orders) {
        po_orders += o.session == Session::PreOpen;
    }
    for (const TradeEvent& t : day.trades) {
        po_trades += t.session == Session::PreOpen;
    }
    std::printf("pre-open (PO) records: %zu orders, %zu trades\n", po_orders, po_trades);
    const Jiffies first_order = day.orders.front().time;
    const Jiffies last_order = day.orders.back().time;
    const bool orders_sorted =
        std::is_sorted(day.orders.begin(), day.orders.end(),
                       [](const OrderEvent& a, const OrderEvent& b) { return a.time < b.time; });
    const bool trades_sorted =
        std::is_sorted(day.trades.begin(), day.trades.end(),
                       [](const TradeEvent& a, const TradeEvent& b) { return a.time < b.time; });
    std::printf("orders: %s - %s (file in time order: %s)\n",
                format_time_of_day(first_order).c_str(), format_time_of_day(last_order).c_str(),
                orders_sorted ? "yes" : "no");
    std::printf("trades: %s - %s (file in time order: %s)\n",
                format_time_of_day(day.trades.front().time).c_str(),
                format_time_of_day(day.trades.back().time).c_str(), trades_sorted ? "yes" : "no");
    std::vector<const TradeEvent*> window; // trades that can be replicated
    for (const TradeEvent& t : day.trades) {
        if (t.time <= last_order) {
            window.push_back(&t);
        }
    }
    std::printf("trades up to the last order (%s): %zu; after it: %zu (their orders are not in "
                "the file)\n",
                format_time_of_day(last_order).c_str(), window.size(),
                day.trades.size() - window.size());

    // ------------------------------------------------------------------
    heading("Contracts");
    std::map<std::string, std::size_t> by_instrument, by_option_type;
    std::set<std::string> underlyings, expiries;
    for (const Contract& c : day.contracts) {
        ++by_instrument[c.instrument];
        ++by_option_type[c.option_type];
        underlyings.insert(c.symbol);
        expiries.insert(c.expiry);
    }
    std::vector<std::size_t> events(day.contracts.size(), 0);
    for (const OrderEvent& o : day.orders) {
        ++events[o.symbol];
    }
    std::printf("contracts: %zu;", day.contracts.size());
    for (const auto& [k, n] : by_instrument) {
        std::printf(" %s %zu", k.c_str(), n);
    }
    std::printf(";");
    for (const auto& [k, n] : by_option_type) {
        std::printf(" %s %zu", k.c_str(), n);
    }
    std::printf("\nunderlyings: %zu:", underlyings.size());
    for (const std::string& u : underlyings) {
        std::printf(" %s", u.c_str());
    }
    std::printf("\nexpiries:");
    for (const std::string& e : expiries) {
        std::printf(" %s", e.c_str());
    }
    std::printf("\n");
    std::size_t with_events = 0, ge100 = 0, ge1000 = 0, single = 0;
    SymbolId busiest = 0;
    std::vector<std::size_t> nonzero;
    for (SymbolId s = 0; s < events.size(); ++s) {
        if (events[s] == 0) {
            continue;
        }
        ++with_events;
        nonzero.push_back(events[s]);
        ge100 += events[s] >= 100;
        ge1000 += events[s] >= 1000;
        single += events[s] == 1;
        busiest = events[s] > events[busiest] ? s : busiest;
    }
    std::sort(nonzero.begin(), nonzero.end());
    std::printf("contracts with order events: %zu; events per contract: median %zu, max %zu (%s); "
                ">= 100: %zu; >= 1000: %zu; exactly 1: %zu\n",
                with_events, nonzero.empty() ? 0 : nonzero[nonzero.size() / 2], events[busiest],
                day.instruments.name(busiest).c_str(), ge100, ge1000, single);

    // ------------------------------------------------------------------
    heading("Order events");
    std::size_t entries = 0, modifies = 0, cancels = 0, ioc = 0, sl = 0, market = 0;
    std::map<std::string, std::size_t> events_by_instrument;
    for (const OrderEvent& o : day.orders) {
        entries += o.activity == Activity::Entry;
        modifies += o.activity == Activity::Modify;
        cancels += o.activity == Activity::Cancel;
        ioc += o.ioc;
        sl += o.stop_loss;
        market += o.market;
        ++events_by_instrument[contract(o.symbol).instrument];
    }
    const std::size_t n_events = day.orders.size();
    std::printf("events: %zu (entries %s, modifies %s, cancels %s);", n_events,
                pct(entries, n_events).c_str(), pct(modifies, n_events).c_str(),
                pct(cancels, n_events).c_str());
    for (const auto& [k, n] : events_by_instrument) {
        std::printf(" %s %zu", k.c_str(), n);
    }
    std::printf("\nevents flagged IOC: %zu (%s); stop-loss: %zu; market: %zu\n", ioc,
                pct(ioc, n_events).c_str(), sl, market);

    // ------------------------------------------------------------------
    heading("Order numbers and lifecycles");
    std::unordered_map<OrderId, Lifecycle> lifecycle;
    lifecycle.reserve(n_events);
    for (const OrderEvent& o : day.orders) {
        lifecycle[o.order_id].push_back(&o);
    }
    OrderId min_id = ~OrderId{0}, max_id = 0;
    std::size_t not_entry_first = 0, plain_changes = 0, plain_ioc = 0, plain_sl = 0,
                plain_market = 0;
    std::map<Combination, std::size_t> orders_by_combination;
    for (const auto& [id, evs] : lifecycle) {
        min_id = std::min(min_id, id);
        max_id = std::max(max_id, id);
        not_entry_first += evs.front()->activity != Activity::Entry;
        const Combination c = evs.front()->combination;
        ++orders_by_combination[c];
        if (c != Combination::None) {
            continue;
        }
        bool changes = false;
        for (const OrderEvent* e : evs) {
            changes |= e->side != evs.front()->side || e->symbol != evs.front()->symbol;
        }
        plain_changes += changes;
        plain_ioc += evs.front()->ioc;
        plain_sl += evs.front()->stop_loss;
        plain_market += evs.front()->market;
    }
    std::printf("distinct orders: %zu; numbers %llu .. %llu; span / count = %.3f\n",
                lifecycle.size(), static_cast<unsigned long long>(min_id),
                static_cast<unsigned long long>(max_id),
                static_cast<double>(max_id - min_id + 1) / static_cast<double>(lifecycle.size()));
    std::printf("orders whose first event is not an entry: %zu (0 means every book starts empty "
                "at 09:15)\n",
                not_entry_first);
    std::printf("orders by combination type:");
    for (const auto& [c, n] : orders_by_combination) {
        std::printf(" %s %zu", combination_name(c), n);
    }
    std::printf("\nplain orders: IOC %zu, stop-loss %zu, market %zu; whose side or contract "
                "changes: %zu\n",
                plain_ioc, plain_sl, plain_market, plain_changes);

    // ------------------------------------------------------------------
    heading("Multi-leg (2-leg, 3-leg) and spread orders");
    std::map<std::tuple<Combination, std::string, std::size_t>, std::size_t> shapes;
    std::map<std::pair<Combination, Activity>, std::size_t> leg_records;
    std::map<std::pair<Combination, bool>, std::size_t> leg_ioc;
    std::size_t negative_price = 0, flag_differs = 0;
    for (const auto& [id, evs] : lifecycle) {
        const Combination c = evs.front()->combination;
        if (c == Combination::None) {
            continue;
        }
        std::set<SymbolId> legs;
        for (const OrderEvent* e : evs) {
            legs.insert(e->symbol);
            ++leg_records[{c, e->activity}];
            ++leg_ioc[{c, e->ioc}];
            negative_price += e->price < 0;
            flag_differs += e->combination != c;
        }
        ++shapes[{c, contract(evs.front()->symbol).instrument, legs.size()}];
    }
    std::printf("orders by (type, instrument of first leg, contracts):");
    for (const auto& [k, n] : shapes) {
        std::printf(" (%s %s %zu) %zu", combination_name(std::get<0>(k)), std::get<1>(k).c_str(),
                    std::get<2>(k), n);
    }
    std::printf("\nleg records by type:");
    for (const auto& [k, n] : leg_records) {
        std::printf(" %s %s %zu", combination_name(k.first),
                    k.second == Activity::Entry    ? "entry"
                    : k.second == Activity::Cancel ? "cancel"
                                                   : "modify",
                    n);
    }
    std::printf("\nleg records by type and IOC flag:");
    for (const auto& [k, n] : leg_ioc) {
        std::printf(" %s %s %zu", combination_name(k.first), k.second ? "IOC" : "not-IOC", n);
    }
    std::printf("\nrecords with a negative price (spread orders): %zu; leg records whose "
                "combination flag differs from their order's first record: %zu (orders are "
                "classified by their first record)\n",
                negative_price, flag_differs);

    // ------------------------------------------------------------------
    heading("Trades inside the order window");
    const auto combination_of = [&lifecycle](OrderId id) {
        const auto it = lifecycle.find(id);
        return it == lifecycle.end() ? Combination::None : it->second.front()->combination;
    };
    std::size_t both_known = 0;
    std::map<std::string, std::size_t> window_by_instrument;
    std::map<std::string, std::size_t> window_by_kind;
    std::set<SymbolId> window_contracts;
    std::map<OrderId, std::map<SymbolId, Qty>> leg_fills; // multi-leg order -> contract -> qty
    for (const TradeEvent* t : window) {
        both_known += lifecycle.contains(t->buy_id) && lifecycle.contains(t->sell_id);
        ++window_by_instrument[contract(t->symbol).instrument];
        window_contracts.insert(t->symbol);
        const Combination b = combination_of(t->buy_id);
        const Combination s = combination_of(t->sell_id);
        const Combination other = b != Combination::None ? b : s;
        const std::string kind = other == Combination::None
                                     ? "plain-plain"
                                     : std::string("with ") + combination_name(other);
        ++window_by_kind[kind];
        for (const OrderId id : {t->buy_id, t->sell_id}) {
            const Combination c = combination_of(id);
            if (c == Combination::TwoLeg || c == Combination::ThreeLeg) {
                leg_fills[id][t->symbol] += t->qty;
            }
        }
    }
    std::printf("trades: %zu in %zu contracts; both orders in the order file: %zu;",
                window.size(), window_contracts.size(), both_known);
    for (const auto& [k, n] : window_by_instrument) {
        std::printf(" %s %zu", k.c_str(), n);
    }
    std::printf("\nby the orders involved:");
    for (const auto& [k, n] : window_by_kind) {
        std::printf(" %s %zu", k.c_str(), n);
    }
    std::size_t traded2 = 0, traded3 = 0, all_legs_equal = 0;
    for (const auto& [id, fills] : leg_fills) {
        const Lifecycle& evs = lifecycle.at(id);
        (evs.front()->combination == Combination::TwoLeg ? traded2 : traded3) += 1;
        std::set<SymbolId> legs;
        for (const OrderEvent* e : evs) {
            legs.insert(e->symbol);
        }
        std::set<Qty> qtys;
        for (const auto& [s, q] : fills) {
            qtys.insert(q);
        }
        all_legs_equal += fills.size() == legs.size() && qtys.size() == 1;
    }
    std::printf("\nmulti-leg orders that traded: 2-leg %zu, 3-leg %zu; every leg traded the same "
                "quantity: %zu\n",
                traded2, traded3, all_legs_equal);
    std::size_t same_jiffy_as_event = 0;
    {
        std::unordered_map<OrderId, std::set<Jiffies>> event_times;
        for (const OrderEvent& o : day.orders) {
            event_times[o.order_id].insert(o.time);
        }
        for (const TradeEvent* t : window) {
            same_jiffy_as_event += event_times[t->buy_id].contains(t->time) ||
                                   event_times[t->sell_id].contains(t->time);
        }
    }
    std::printf("trades stamped in the same jiffy as an event of one of their orders: %zu "
                "(CM: usually 1-6 jiffies later)\n",
                same_jiffy_as_event);

    // ------------------------------------------------------------------
    heading("Trade price vs the older order's price (trades between two plain orders)");
    // Replay order events and in-window trades by time (orders first at equal times),
    // remembering each plain order's price and the time of its last entry or modify.
    struct State {
        Price price = 0;
        Jiffies since = 0;
        bool market = false;
    };
    std::unordered_map<OrderId, State> state;
    std::size_t at_older = 0, at_newer = 0, other_price = 0, same_jiffy = 0, older_market = 0,
                skipped = 0;
    std::size_t oi = 0;
    for (const TradeEvent* t : window) {
        for (; oi < day.orders.size() && day.orders[oi].time <= t->time; ++oi) {
            const OrderEvent& o = day.orders[oi];
            if (o.activity != Activity::Cancel && o.combination == Combination::None) {
                state[o.order_id] = State{o.price, o.time, o.market};
            }
        }
        const auto b = state.find(t->buy_id);
        const auto s = state.find(t->sell_id);
        if (b == state.end() || s == state.end()) {
            ++skipped; // a multi-leg order is involved
            continue;
        }
        if (b->second.since == s->second.since) {
            ++same_jiffy;
            continue;
        }
        const bool buy_older = b->second.since < s->second.since;
        const State& older = buy_older ? b->second : s->second;
        const State& newer = buy_older ? s->second : b->second;
        if (older.market) {
            ++older_market;
        } else if (t->price == older.price) {
            ++at_older;
        } else if (t->price == newer.price) {
            ++at_newer;
        } else {
            ++other_price;
        }
    }
    std::printf("at the older order's price: %zu; at the newer order's: %zu; other: %zu; older "
                "order is a market order: %zu; both last entered/modified in the same jiffy: "
                "%zu; not plain-plain: %zu\n",
                at_older, at_newer, other_price, older_market, same_jiffy, skipped);

    // ------------------------------------------------------------------
    heading("Quantity unit: shares or lots? (gcd of every order and trade quantity)");
    std::map<std::string, std::pair<Qty, Qty>> lot_gcd; // underlying -> (futures, options)
    for (const OrderEvent& o : day.orders) {
        auto& g = lot_gcd[contract(o.symbol).symbol];
        Qty& slot = is_future(contract(o.symbol)) ? g.first : g.second;
        slot = std::gcd(slot, o.qty);
    }
    for (const TradeEvent& t : day.trades) {
        auto& g = lot_gcd[contract(t.symbol).symbol];
        Qty& slot = is_future(contract(t.symbol)) ? g.first : g.second;
        slot = std::gcd(slot, t.qty);
    }
    std::size_t both_kinds = 0, agree = 0, gcd_one = 0;
    std::printf("underlying: lot (futures gcd / options gcd)\n ");
    for (const auto& [u, g] : lot_gcd) {
        both_kinds += g.first != 0 && g.second != 0;
        agree += g.first != 0 && g.first == g.second;
        gcd_one += std::gcd(g.first, g.second) == 1;
        std::printf(" %s %lld/%lld", u.c_str(), static_cast<long long>(g.first),
                    static_cast<long long>(g.second));
    }
    std::printf("\nunderlyings with futures and options: %zu; same gcd for both: %zu; gcd 1: %zu\n",
                both_kinds, agree, gcd_one);
    std::size_t one_lot = 0, two_to_five = 0, more = 0;
    Qty max_lots = 0;
    for (const OrderEvent& o : day.orders) {
        if (o.activity != Activity::Entry) {
            continue;
        }
        const auto& g = lot_gcd[contract(o.symbol).symbol];
        const Qty lots = o.qty / std::gcd(g.first, g.second);
        one_lot += lots == 1;
        two_to_five += lots >= 2 && lots <= 5;
        more += lots > 5;
        max_lots = std::max(max_lots, lots);
    }
    std::printf("entry records by size in lots: 1 lot %zu; 2-5 lots %zu; more %zu; largest %lld\n",
                one_lot, two_to_five, more, static_cast<long long>(max_lots));

    // ------------------------------------------------------------------
    heading("Modify quantity: new total, or new remaining? (plain orders)");
    std::unordered_map<OrderId, std::vector<std::pair<Jiffies, Qty>>> fills;
    for (const TradeEvent* t : window) {
        fills[t->buy_id].emplace_back(t->time, t->qty);
        fills[t->sell_id].emplace_back(t->time, t->qty);
    }
    const auto filled_by = [&fills](OrderId id, Jiffies time) {
        Qty q = 0;
        if (const auto f = fills.find(id); f != fills.end()) {
            for (const auto& [t, qty] : f->second) {
                q += t <= time ? qty : 0;
            }
        }
        return q;
    };
    // As for CM: orders filled both before and after their last modify. Fills in the modify's
    // own jiffy count as "after": F&O trades carry the time of the event that caused them, so
    // such a fill was caused by the modify itself.
    std::size_t considered = 0, fits_total = 0, fits_remaining = 0, fits_both = 0;
    for (const auto& [id, evs] : lifecycle) {
        if (evs.front()->combination != Combination::None) {
            continue;
        }
        const OrderEvent* last_modify = nullptr;
        for (const OrderEvent* e : evs) {
            if (e->activity == Activity::Modify) {
                last_modify = e;
            }
        }
        if (last_modify == nullptr || evs.back()->activity == Activity::Cancel) {
            continue;
        }
        const Qty before = filled_by(id, last_modify->time - 1);
        const Qty all = filled_by(id, last_order);
        const Qty after = all - before;
        if (before == 0 || after == 0) {
            continue;
        }
        ++considered;
        const bool total = last_modify->qty - before == after;
        const bool remaining = last_modify->qty == after;
        fits_both += total && remaining;
        fits_total += total && !remaining;
        fits_remaining += remaining && !total;
    }
    std::printf("orders filled both before and after their last modify (not cancelled): %zu; "
                "later fills use up 'modify qty - earlier fills' (TOTAL): %zu; use up 'modify qty' "
                "(REMAINING): %zu; both: %zu\n",
                considered, fits_total, fits_remaining, fits_both);

    // ------------------------------------------------------------------
    heading("Disclosed volume field");
    std::map<std::pair<Activity, std::string>, std::size_t> dq;
    std::size_t partial = 0, partial_is_unfilled = 0;
    for (const OrderEvent& o : day.orders) {
        const char* kind = o.disclosed == 0       ? "0"
                           : o.disclosed == o.qty ? "= qty"
                           : o.disclosed < o.qty  ? "between"
                                                  : "> qty";
        ++dq[{o.activity, kind}];
        if (o.disclosed > 0 && o.disclosed < o.qty) {
            ++partial;
            partial_is_unfilled += o.disclosed == o.qty - filled_by(o.order_id, o.time);
        }
    }
    for (const auto& [k, n] : dq) {
        std::printf("%-7s DQ %-8s %7zu\n",
                    k.first == Activity::Entry    ? "entry"
                    : k.first == Activity::Cancel ? "cancel"
                                                  : "modify",
                    k.second.c_str(), n);
    }
    std::printf("records with 0 < DQ < qty: %zu; of these, DQ = qty minus filled so far: %zu\n",
                partial, partial_is_unfilled);

    // ------------------------------------------------------------------
    heading("Stop-loss: repeated entry records");
    std::size_t repeated = 0, repeated_sl = 0, identical = 0, gap0 = 0, gap1 = 0, gap2_20 = 0,
                gap_more = 0;
    for (const auto& [id, evs] : lifecycle) {
        std::vector<const OrderEvent*> entry_records;
        for (const OrderEvent* e : evs) {
            if (e->activity == Activity::Entry) {
                entry_records.push_back(e);
            }
        }
        if (entry_records.size() < 2 || evs.front()->combination != Combination::None) {
            continue;
        }
        ++repeated;
        const OrderEvent& a = *entry_records[0];
        const OrderEvent& b = *entry_records[1];
        repeated_sl += a.stop_loss;
        identical += a.side == b.side && a.symbol == b.symbol && a.qty == b.qty &&
                     a.price == b.price && a.trigger == b.trigger && a.market == b.market &&
                     a.stop_loss == b.stop_loss && a.ioc == b.ioc && a.disclosed == b.disclosed;
        const Jiffies gap = b.time - a.time;
        gap0 += gap == 0;
        gap1 += gap == 1;
        gap2_20 += gap >= 2 && gap <= 20;
        gap_more += gap > 20;
    }
    std::printf("plain orders with more than one entry record: %zu; stop-loss: %zu; every field "
                "but the time identical: %zu\n",
                repeated, repeated_sl, identical);
    std::printf("gap to the repeat: 0 jiffies %zu; 1 %zu; 2-20 %zu; more than 20 %zu\n", gap0,
                gap1, gap2_20, gap_more);

    // ------------------------------------------------------------------
    // CM's band is 3% of the last traded price, at least 50 paise
    // (docs/rules/market-price-protection.md). How far past the last price did F&O market
    // orders trade? The last price is the contract's previous trade in the file.
    heading("Market orders: worst fill vs the last traded price (plain market entries)");
    std::size_t market_entries = 0, market_filled = 0, market_no_ltp = 0, market_past_cm_band = 0;
    Price worst_paise = 0;
    std::int64_t worst_bp = 0; // basis points, truncated
    const OrderEvent* worst_order = nullptr;
    Price worst_ltp = 0, worst_price = 0;
    for (const OrderEvent& o : day.orders) {
        if (o.activity != Activity::Entry || !o.market || o.stop_loss ||
            o.combination != Combination::None) {
            continue;
        }
        ++market_entries;
        Price ltp = 0;
        Price worst = 0;
        Qty filled = 0;
        for (const TradeEvent* t : window) {
            if (t->symbol != o.symbol) {
                continue;
            }
            const bool mine = t->buy_id == o.order_id || t->sell_id == o.order_id;
            if (mine && t->time >= o.time) {
                worst = filled == 0 ? t->price
                        : o.side == Side::Buy ? std::max(worst, t->price)
                                              : std::min(worst, t->price);
                filled += t->qty;
            } else if (filled == 0) {
                ltp = t->price; // trades before the order's first fill
            }
        }
        market_filled += filled == o.qty;
        if (filled == 0 || ltp == 0) {
            market_no_ltp += filled != 0;
            continue;
        }
        const Price past = o.side == Side::Buy ? worst - ltp : ltp - worst;
        const std::int64_t bp = past * 10'000 / ltp;
        market_past_cm_band += past > std::max<Price>(ltp * 3 / 100, 50);
        if (bp > worst_bp) {
            worst_bp = bp;
            worst_paise = past;
            worst_order = &o;
            worst_ltp = ltp;
            worst_price = worst;
        }
    }
    std::printf("market entries: %zu; filled completely: %zu; first fill with no earlier trade in "
                "the contract: %zu; worst fill past CM's band (3%%, at least 50 paise): %zu\n",
                market_entries, market_filled, market_no_ltp, market_past_cm_band);
    if (worst_order != nullptr) {
        std::printf("furthest past the last price: %lld paise, %lld.%02lld%% (truncated): %s %s, "
                    "last price %lld, worst fill %lld\n",
                    static_cast<long long>(worst_paise), static_cast<long long>(worst_bp / 100),
                    static_cast<long long>(worst_bp % 100), day.instruments.name(worst_order->symbol).c_str(),
                    worst_order->side == Side::Buy ? "buy" : "sell", static_cast<long long>(worst_ltp),
                    static_cast<long long>(worst_price));
    }

    // ------------------------------------------------------------------
    heading("Tick size (gcd of plain limit prices and trade prices per contract)");
    std::vector<Price> price_gcd(day.contracts.size(), 0);
    for (const OrderEvent& o : day.orders) {
        if (o.combination == Combination::None && o.price > 0) {
            price_gcd[o.symbol] = std::gcd(price_gcd[o.symbol], o.price);
        }
    }
    for (const TradeEvent& t : day.trades) {
        price_gcd[t.symbol] = std::gcd(price_gcd[t.symbol], t.price);
    }
    std::size_t tick5 = 0, not5 = 0;
    for (const Price g : price_gcd) {
        tick5 += g != 0 && g % 5 == 0;
        not5 += g != 0 && g % 5 != 0;
    }
    std::printf("contracts with every price a multiple of 5 paise: %zu; with some price not: %zu\n",
                tick5, not5);

    // ------------------------------------------------------------------
    heading("Burst: order events per second and per millisecond");
    std::map<Jiffies, std::size_t> per_second;
    for (const OrderEvent& o : day.orders) {
        ++per_second[o.time / kJiffiesPerSecond];
    }
    std::printf("per wall-clock second:");
    for (const auto& [s, n] : per_second) {
        std::printf(" %zu", n);
    }
    const Jiffies one_ms = (kJiffiesPerSecond + 999) / 1000; // 66 jiffies = 1.007 ms
    std::size_t busiest_ms = 0;
    for (std::size_t lo = 0, hi = 0; hi < day.orders.size(); ++hi) {
        while (day.orders[hi].time - day.orders[lo].time >= one_ms) {
            ++lo;
        }
        busiest_ms = std::max(busiest_ms, hi - lo + 1);
    }
    std::printf("\nbusiest 1 ms window: %zu events\n", busiest_ms);
    return 0;
}
