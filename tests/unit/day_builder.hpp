#pragma once

// Small hand-built NSE days for the replay tests: the events NSE would log for one
// instrument, AAA (previous close 100.00), with times relative to the session starts.

#include "nse/day.hpp"
#include "replay/oracle.hpp"

#include <vector>

namespace nse::testing {

using namespace nse::data;

constexpr Jiffies kSecond = 65'536;
constexpr Jiffies kMidnight = 16'171LL * 86'400 * kSecond; // 10 Apr 2024, 00:00 IST
constexpr Jiffies kPreOpen = kMidnight + (9 * 3600) * kSecond;
constexpr Jiffies kAuction = kMidnight + (9 * 3600 + 7 * 60 + 30) * kSecond;
constexpr Jiffies kConvert = kMidnight + (9 * 3600 + 7 * 60 + 43) * kSecond;
constexpr Jiffies kOpen = kMidnight + (9 * 3600 + 15 * 60) * kSecond;

struct DayBuilder {
    Day day;
    SymbolId sym;
    std::vector<BhavRow> bhav;

    DayBuilder() : sym(day.instruments.intern("AAA", "EQ")) {
        BhavRow row;
        row.symbol = "AAA";
        row.series = "EQ";
        row.prev_close = 10'000;
        bhav.push_back(row);
    }

    OrderEvent& add(Jiffies time, OrderId id, Session session, Activity activity, Side side, Qty qty,
                    Price price) {
        OrderEvent e;
        e.time = time;
        e.order_id = id;
        e.symbol = sym;
        e.session = session;
        e.activity = activity;
        e.side = side;
        e.qty = qty;
        e.price = price;
        e.market = price == 0;
        day.orders.push_back(e);
        return day.orders.back();
    }
    OrderEvent& rm(Jiffies t, OrderId id, Activity a, Side s, Qty q, Price p) {
        return add(kOpen + t, id, Session::Regular, a, s, q, p);
    }
    void trade(Jiffies time, Session session, OrderId buy, OrderId sell, Qty qty, Price price) {
        TradeEvent t;
        t.time = time;
        t.trade_id = day.trades.size() + 1;
        t.symbol = sym;
        t.session = session;
        t.price = price;
        t.qty = qty;
        t.buy_id = buy;
        t.sell_id = sell;
        day.trades.push_back(t);
    }
    void rm_trade(Jiffies t, OrderId buy, OrderId sell, Qty qty, Price price) {
        trade(kOpen + t, Session::Regular, buy, sell, qty, price);
    }
    // The oracle drops the file's final jiffy, so every test ends with a throwaway event.
    replay::OracleReport run(Jiffies end = 1'000) {
        rm(end, 999'999, Activity::Entry, Side::Buy, 1, 5'000);
        return replay::run_oracle(day, bhav);
    }
};

} // namespace nse::testing
