// nse_stats: facts about the NSE sample that the replication depends on.
// Answers the open questions in docs/data-format.md with exact counts.
//
//   nse_stats [--data-dir DIR]      (default: $NSE_DATA_DIR, else ~/data/nse)
//
// Output is derived counts only (no raw records), so it can be committed.

#include "nse/day.hpp"
#include "nse/parse.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;
using namespace nse;
using namespace nse::data;

namespace {

struct Paths {
    fs::path orders;
    fs::path trades;
    fs::path bhavcopy;
};

Paths find_paths(const fs::path& data_dir) {
    Paths p;
    const fs::path cm = data_dir / "raw" / "cm" / "CM segment";
    p.orders = cm / "CASH_Orders_DDMMYYYY.txt";
    p.trades = cm / "CASH_Trades_DDMMYYYY.txt";
    for (const auto& entry : fs::directory_iterator(data_dir / "raw" / "bhavcopy")) {
        if (entry.path().extension() == ".csv") {
            p.bhavcopy = entry.path();
        }
    }
    return p;
}

void heading(const char* title) { std::printf("\n== %s\n", title); }

const char* session_name(Session s) { return s == Session::PreOpen ? "pre-open (PO)" : "regular (RM)"; }

double pct(std::size_t part, std::size_t whole) {
    return whole == 0 ? 0.0 : 100.0 * static_cast<double>(part) / static_cast<double>(whole);
}

} // namespace

int main(int argc, char** argv) {
    fs::path data_dir;
    if (const char* env = std::getenv("NSE_DATA_DIR")) {
        data_dir = env;
    } else if (const char* home = std::getenv("HOME")) {
        data_dir = fs::path(home) / "data" / "nse";
    }
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
        } else {
            std::fprintf(stderr, "usage: %s [--data-dir DIR]\n", argv[0]);
            return 2;
        }
    }

    const Paths paths = find_paths(data_dir);
    const auto t0 = std::chrono::steady_clock::now();
    const Day day = load_day(paths.orders, paths.trades);
    const auto t1 = std::chrono::steady_clock::now();
    const std::vector<BhavRow> bhav = load_bhavcopy(paths.bhavcopy);
    const double load_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    // ------------------------------------------------------------------
    heading("Files");
    std::printf("order lines: %zu (%zu NSE test-symbol lines skipped)\n", day.counts.order_lines,
                day.counts.order_lines_test);
    std::printf("trade lines: %zu (%zu NSE test-symbol lines skipped)\n", day.counts.trade_lines,
                day.counts.trade_lines_test);
    std::printf("parse + load time: %.0f ms (text files, both together)\n", load_ms);
    std::printf("bhavcopy rows: %zu\n", bhav.size());
    std::map<std::string, std::size_t> by_series;
    for (SymbolId s = 0; s < day.instruments.size(); ++s) {
        ++by_series[day.instruments.at(s).series];
    }
    std::printf("instruments (symbol + series): %zu;", day.instruments.size());
    for (const auto& [series, n] : by_series) {
        if (n >= 5) {
            std::printf(" %s %zu", series.c_str(), n);
        }
    }
    std::printf(" (series with < 5 instruments not listed)\n");

    // ------------------------------------------------------------------
    heading("Sessions");
    Jiffies rm_last_order = 0;
    for (const Session s : {Session::PreOpen, Session::Regular}) {
        std::size_t entries = 0, modifies = 0, cancels = 0;
        Jiffies first = 0, last = 0;
        bool any = false;
        for (const OrderEvent& o : day.orders) {
            if (o.session != s) {
                continue;
            }
            entries += o.activity == Activity::Entry;
            modifies += o.activity == Activity::Modify;
            cancels += o.activity == Activity::Cancel;
            first = any ? std::min(first, o.time) : o.time;
            last = any ? std::max(last, o.time) : o.time;
            any = true;
        }
        const std::size_t total = entries + modifies + cancels;
        std::printf("%s orders: %zu events (entries %.1f%%, modifies %.1f%%, cancels %.1f%%), %s - %s\n",
                    session_name(s), total, pct(entries, total), pct(modifies, total),
                    pct(cancels, total), format_time_of_day(first).c_str(),
                    format_time_of_day(last).c_str());
        if (s == Session::Regular) {
            rm_last_order = last;
        }
        std::size_t n = 0;
        Jiffies tf = 0, tl = 0;
        for (const TradeEvent& t : day.trades) {
            if (t.session == s) {
                tf = n == 0 ? t.time : std::min(tf, t.time);
                tl = std::max(tl, t.time);
                ++n;
            }
        }
        std::printf("%s trades: %zu, %s - %s\n", session_name(s), n,
                    format_time_of_day(tf).c_str(), format_time_of_day(tl).c_str());
    }
    std::printf("Note: the order file stops at %s (it is cut at a fixed record count); the trade\n"
                "file continues later. Only trades up to that time can be replicated.\n",
                format_time_of_day(rm_last_order).c_str());

    // ------------------------------------------------------------------
    heading("Order numbers and lifecycles");
    std::unordered_map<OrderId, std::vector<const OrderEvent*>> lifecycle;
    lifecycle.reserve(day.orders.size());
    for (const OrderEvent& o : day.orders) {
        lifecycle[o.order_id].push_back(&o);
    }
    OrderId min_id = ~OrderId{0}, max_id = 0;
    std::size_t not_starting_with_entry = 0, side_or_symbol_changes = 0, po_into_rm = 0;
    for (const auto& [id, events] : lifecycle) {
        min_id = std::min(min_id, id);
        max_id = std::max(max_id, id);
        not_starting_with_entry += events.front()->activity != Activity::Entry;
        bool changes = false, has_po = false, has_rm = false;
        for (const OrderEvent* e : events) {
            changes |= e->side != events.front()->side || e->symbol != events.front()->symbol;
            has_po |= e->session == Session::PreOpen;
            has_rm |= e->session == Session::Regular;
        }
        side_or_symbol_changes += changes;
        po_into_rm += has_po && has_rm;
    }
    std::printf("distinct orders: %zu; numbers %llu .. %llu; span / count = %.3f (1.0 = no gaps)\n",
                lifecycle.size(), static_cast<unsigned long long>(min_id),
                static_cast<unsigned long long>(max_id),
                static_cast<double>(max_id - min_id + 1) / static_cast<double>(lifecycle.size()));
    std::printf("orders whose first event is not an entry: %zu\n", not_starting_with_entry);
    std::printf("orders whose side or instrument changes: %zu\n", side_or_symbol_changes);
    std::printf("pre-open orders modified or cancelled in the regular market: %zu\n", po_into_rm);

    // ------------------------------------------------------------------
    heading("Regular-market trades inside the order window");
    std::unordered_set<OrderId> po_orders;
    for (const OrderEvent& o : day.orders) {
        if (o.session == Session::PreOpen) {
            po_orders.insert(o.order_id);
        }
    }
    std::size_t rm_in_window = 0, both_known = 0, touch_po = 0;
    for (const TradeEvent& t : day.trades) {
        if (t.session != Session::Regular || t.time > rm_last_order) {
            continue;
        }
        ++rm_in_window;
        both_known += lifecycle.contains(t.buy_id) && lifecycle.contains(t.sell_id);
        touch_po += po_orders.contains(t.buy_id) || po_orders.contains(t.sell_id);
    }
    std::printf("trades: %zu; both orders present in the order file: %zu (%.2f%%)\n", rm_in_window,
                both_known, pct(both_known, rm_in_window));
    std::printf("trades involving an order entered in pre-open: %zu\n", touch_po);

    // ------------------------------------------------------------------
    heading("Modify quantity: new total, or new remaining?");
    // Fills per order from trades inside the window.
    std::unordered_map<OrderId, std::vector<std::pair<Jiffies, Qty>>> fills;
    for (const TradeEvent& t : day.trades) {
        if (t.time <= rm_last_order) {
            fills[t.buy_id].emplace_back(t.time, t.qty);
            fills[t.sell_id].emplace_back(t.time, t.qty);
        }
    }
    std::size_t considered = 0, fits_total = 0, fits_remaining = 0, fits_both = 0,
                remaining_consistent = 0, contradicts_remaining = 0;
    for (const auto& [id, events] : lifecycle) {
        if (events.back()->activity == Activity::Cancel) {
            continue;
        }
        const OrderEvent* last_modify = nullptr;
        for (const OrderEvent* e : events) {
            if (e->activity == Activity::Modify) {
                last_modify = e;
            }
        }
        const auto f = fills.find(id);
        if (last_modify == nullptr || f == fills.end()) {
            continue;
        }
        Qty before = 0, after = 0;
        for (const auto& [time, qty] : f->second) {
            (time < last_modify->time ? before : after) += qty;
        }
        if (before == 0 || after == 0) {
            continue;
        }
        ++considered;
        const bool total = last_modify->qty - before == after;
        const bool remaining = last_modify->qty == after;
        fits_both += total && remaining;
        fits_total += total && !remaining;
        fits_remaining += remaining && !total;
        if (!total && !remaining) {
            // Still resting at the end of the file: fine for "remaining" if fills fit within it.
            (after < last_modify->qty ? remaining_consistent : contradicts_remaining) += 1;
        }
    }
    std::printf("orders filled both before and after their last modify (and not cancelled): %zu\n",
                considered);
    std::printf("  later fills exactly use up 'modify qty - earlier fills' (TOTAL):   %zu\n", fits_total);
    std::printf("  later fills exactly use up 'modify qty'               (REMAINING): %zu\n",
                fits_remaining);
    std::printf("  fit both: %zu; still resting at file end, consistent with REMAINING: %zu; "
                "contradict REMAINING: %zu\n",
                fits_both, remaining_consistent, contradicts_remaining);

    // ------------------------------------------------------------------
    heading("Disclosed quantity (DQ)");
    std::map<std::string, std::size_t> dq;
    for (const OrderEvent& o : day.orders) {
        if (o.activity == Activity::Cancel) {
            continue;
        }
        const char* kind = o.disclosed == 0       ? "DQ = 0"
                           : o.disclosed == o.qty ? "DQ = qty"
                           : o.disclosed < o.qty  ? "0 < DQ < qty"
                                                  : "DQ > qty";
        ++dq[std::string(o.session == Session::PreOpen ? "PO " : "RM ") +
             (o.activity == Activity::Entry ? "entry  " : "modify ") + kind];
    }
    for (const auto& [k, n] : dq) {
        std::printf("%-28s %7zu\n", k.c_str(), n);
    }
    std::size_t partial = 0, fill_above_dq = 0;
    for (const OrderEvent& o : day.orders) {
        if (o.session == Session::Regular && o.activity == Activity::Entry && o.disclosed > 0 &&
            o.disclosed < o.qty) {
            ++partial;
            const auto f = fills.find(o.order_id);
            if (f != fills.end() &&
                std::any_of(f->second.begin(), f->second.end(),
                            [&](const auto& tq) { return tq.second > o.disclosed; })) {
                ++fill_above_dq;
            }
        }
    }
    std::printf("RM entries with 0 < DQ < qty: %zu; of these, with a single fill larger than DQ: %zu\n",
                partial, fill_above_dq);

    // ------------------------------------------------------------------
    heading("Tick size per instrument (inferred: gcd of every order and trade price)");
    std::vector<Price> price_gcd(day.instruments.size(), 0);
    for (const OrderEvent& o : day.orders) {
        if (o.price > 0) {
            price_gcd[o.symbol] = std::gcd(price_gcd[o.symbol], o.price);
        }
    }
    for (const TradeEvent& t : day.trades) {
        price_gcd[t.symbol] = std::gcd(price_gcd[t.symbol], t.price);
    }
    std::map<std::string, std::pair<std::size_t, std::size_t>> tick_by_series; // 5-paise ok / not
    std::size_t tick5 = 0, tick1 = 0, no_prices = 0;
    for (SymbolId s = 0; s < day.instruments.size(); ++s) {
        if (price_gcd[s] == 0) {
            ++no_prices;
            continue;
        }
        auto& slot = tick_by_series[day.instruments.at(s).series];
        if (price_gcd[s] % 5 == 0) {
            ++tick5;
            ++slot.first;
        } else {
            ++tick1;
            ++slot.second;
        }
    }
    std::printf("every price a multiple of 5 paise: %zu instruments; some price not: %zu "
                "(so the tick must be 1 paisa); no prices: %zu\n",
                tick5, tick1, no_prices);
    std::printf("instruments needing a 1-paisa tick, by series:");
    for (const auto& [series, counts] : tick_by_series) {
        if (counts.second > 0) {
            std::printf(" %s %zu/%zu", series.c_str(), counts.second, counts.first + counts.second);
        }
    }
    std::printf("\n");

    // ------------------------------------------------------------------
    heading("Pre-open session and the opening auction");
    std::vector<Jiffies> last_po_order(day.instruments.size(), 0);
    for (const OrderEvent& o : day.orders) {
        if (o.session == Session::PreOpen) {
            last_po_order[o.symbol] = std::max(last_po_order[o.symbol], o.time);
        }
    }
    std::vector<std::set<Price>> auction_prices(day.instruments.size());
    std::vector<Jiffies> auction_time(day.instruments.size(), 0);
    for (const TradeEvent& t : day.trades) {
        if (t.session == Session::PreOpen) {
            auction_prices[t.symbol].insert(t.price);
            auction_time[t.symbol] = t.time;
        }
    }
    std::size_t with_po_orders = 0, with_auction = 0, multi_price = 0;
    Jiffies close_min = 0, close_max = 0, auction_min = 0, auction_max = 0;
    for (SymbolId s = 0; s < day.instruments.size(); ++s) {
        if (last_po_order[s] != 0) {
            close_min = with_po_orders == 0 ? last_po_order[s] : std::min(close_min, last_po_order[s]);
            close_max = std::max(close_max, last_po_order[s]);
            ++with_po_orders;
        }
        if (!auction_prices[s].empty()) {
            auction_min = with_auction == 0 ? auction_time[s] : std::min(auction_min, auction_time[s]);
            auction_max = std::max(auction_max, auction_time[s]);
            ++with_auction;
            multi_price += auction_prices[s].size() > 1;
        }
    }
    std::printf("instruments with pre-open orders: %zu; last pre-open order per instrument: %s - %s\n",
                with_po_orders, format_time_of_day(close_min).c_str(),
                format_time_of_day(close_max).c_str());
    std::printf("instruments with auction trades: %zu; auction trade times %s - %s; "
                "instruments with more than one auction price: %zu\n",
                with_auction, format_time_of_day(auction_min).c_str(),
                format_time_of_day(auction_max).c_str(), multi_price);

    heading("Auction price vs the bhavcopy's official OPEN");
    std::size_t equal = 0, differ = 0, missing = 0;
    std::vector<std::string> differences;
    std::unordered_map<std::string, const BhavRow*> bhav_index;
    for (const BhavRow& row : bhav) {
        bhav_index[row.symbol + '-' + row.series] = &row;
    }
    for (SymbolId s = 0; s < day.instruments.size(); ++s) {
        if (auction_prices[s].size() != 1) {
            continue;
        }
        const auto it = bhav_index.find(day.instruments.name(s));
        if (it == bhav_index.end()) {
            ++missing;
            continue;
        }
        const Price auction = *auction_prices[s].begin();
        if (auction == it->second->open) {
            ++equal;
        } else {
            ++differ;
            differences.push_back(day.instruments.name(s) + " auction " + std::to_string(auction) +
                                  " open " + std::to_string(it->second->open));
        }
    }
    std::printf("equal: %zu; different: %zu; instrument not in bhavcopy: %zu\n", equal, differ,
                missing);
    for (const std::string& d : differences) {
        std::printf("  %s\n", d.c_str());
    }

    // ------------------------------------------------------------------
    heading("Market orders in the regular market: what happens to the unfilled part?");
    std::size_t market_entries = 0, later_modified = 0, later_cancelled = 0, partly_then_modified = 0;
    for (const auto& [id, events] : lifecycle) {
        const OrderEvent* entry = events.front();
        if (entry->session != Session::Regular || entry->activity != Activity::Entry || !entry->market) {
            continue;
        }
        ++market_entries;
        bool modified = false, cancelled = false;
        for (const OrderEvent* e : events) {
            modified |= e->activity == Activity::Modify;
            cancelled |= e->activity == Activity::Cancel;
        }
        later_modified += modified;
        later_cancelled += cancelled;
        if (modified) {
            const auto f = fills.find(id);
            partly_then_modified += f != fills.end() && !f->second.empty();
        }
    }
    std::printf("market entries: %zu; later modified: %zu (%zu of them after a partial fill); "
                "later cancelled: %zu\n",
                market_entries, later_modified, partly_then_modified, later_cancelled);
    std::printf("A later modify or cancel shows the unfilled part stayed in the book (%zu orders).\n"
                "For the rest, order events alone don't say; Mode O replay (10.2) will.\n",
                later_modified + later_cancelled);

    std::size_t po_market = 0, po_market_into_rm = 0;
    for (const auto& [id, events] : lifecycle) {
        if (events.front()->session != Session::PreOpen || !events.front()->market) {
            continue;
        }
        ++po_market;
        po_market_into_rm += std::any_of(events.begin(), events.end(), [](const OrderEvent* e) {
            return e->session == Session::Regular;
        });
    }
    std::printf("pre-open market orders: %zu; later modified or cancelled in the regular market: "
                "%zu (unfilled auction market orders carry over into continuous trading)\n",
                po_market, po_market_into_rm);

    // ------------------------------------------------------------------
    heading("Burst: regular-market order events per millisecond");
    std::vector<Jiffies> rm_times;
    for (const OrderEvent& o : day.orders) {
        if (o.session == Session::Regular) {
            rm_times.push_back(o.time);
        }
    }
    const Jiffies one_ms = (kJiffiesPerSecond + 999) / 1000; // 66 jiffies = 1.007 ms
    std::size_t busiest_ms = 0, busiest_s = 0;
    for (std::size_t lo = 0, hi = 0, lo_s = 0; hi < rm_times.size(); ++hi) {
        while (rm_times[hi] - rm_times[lo] >= one_ms) {
            ++lo;
        }
        while (rm_times[hi] - rm_times[lo_s] >= kJiffiesPerSecond) {
            ++lo_s;
        }
        busiest_ms = std::max(busiest_ms, hi - lo + 1);
        busiest_s = std::max(busiest_s, hi - lo_s + 1);
    }
    const double span_ms =
        rm_times.empty() ? 0.0
                         : static_cast<double>(rm_times.back() - rm_times.front()) * 1000.0 /
                               static_cast<double>(kJiffiesPerSecond);
    std::printf("events: %zu over %.0f ms (average %.1f per ms); busiest 1 ms window: %zu events; "
                "busiest 1 s window: %zu events\n",
                rm_times.size(), span_ms,
                span_ms > 0 ? static_cast<double>(rm_times.size()) / span_ms : 0.0, busiest_ms,
                busiest_s);
    return 0;
}
