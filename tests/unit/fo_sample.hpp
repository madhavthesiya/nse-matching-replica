#pragma once

// F&O test days, shared by the Mode O and Mode M tests.
//
// FoDay: a small hand-built F&O day (books start empty at 09:15, no pre-open, no
// bhavcopy). FoSampleWriter + build_fo_sample: a synthetic F&O sample, the CI stand-in
// for NSE's file (real data never enters CI). Our engine matches random order flow on
// three contracts; every order, modify, cancel and trade is written in NSE's 112/124-byte
// F&O layout, with 2-leg and spread orders mixed in.

#include "day_builder.hpp"
#include "matching/event_recorder.hpp"
#include "matching/order_book.hpp"
#include "nse/day.hpp"
#include "nse/parse.hpp"
#include "testkit/order_generator.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nse::testing {

inline const data::Contract kFut{"HDFCBANK", "FUTSTK", "25Apr2024", 0, "FF"};
inline const data::Contract kFarFut{"HDFCBANK", "FUTSTK", "30May2024", 0, "FF"};
inline const data::Contract kCall{"HDFCBANK", "OPTSTK", "25Apr2024", 155'000, "CE"};

// A hand-built F&O day: books start empty at 09:15, no pre-open, no bhavcopy.
struct FoDay {
    data::Day day;

    FoDay() { day.segment = data::Segment::Fo; }

    SymbolId contract(const data::Contract& c) {
        const SymbolId id = day.instruments.intern(c.symbol, data::contract_series(c));
        if (id == day.contracts.size()) {
            day.contracts.push_back(c);
        }
        return id;
    }
    data::OrderEvent& rm(Jiffies t, OrderId id, SymbolId s, data::Activity a, Side side, Qty q, Price p,
                         data::Combination combination = data::Combination::None) {
        data::OrderEvent e;
        e.time = kOpen + t;
        e.order_id = id;
        e.symbol = s;
        e.activity = a;
        e.side = side;
        e.qty = q;
        e.price = p;
        e.ioc = combination == data::Combination::TwoLeg || combination == data::Combination::ThreeLeg;
        e.combination = combination;
        e.disclosed = q; // F&O: 0 or the whole quantity
        day.orders.push_back(e);
        return day.orders.back();
    }
    void trade(Jiffies t, SymbolId s, OrderId buy, OrderId sell, Qty q, Price p) {
        data::TradeEvent x;
        x.time = kOpen + t;
        x.trade_id = day.trades.size() + 1;
        x.symbol = s;
        x.price = p;
        x.qty = q;
        x.buy_id = buy;
        x.sell_id = sell;
        day.trades.push_back(x);
    }
    // The oracle drops the file's final jiffy, so every day ends with a throwaway event.
    void end() { rm(1'000, 999'999, 0, data::Activity::Entry, Side::Buy, 1, 5); }
};

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        path = std::filesystem::temp_directory_path() /
               ("nse_fo_test_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

// Writes what our engine does as NSE's F&O records.
class FoSampleWriter {
public:
    explicit FoSampleWriter(std::vector<data::Contract> contracts) : contracts_(std::move(contracts)) {
        for (std::size_t s = 0; s < contracts_.size(); ++s) {
            books_.push_back(std::make_unique<OrderBook>(recorder_, 5));
        }
    }

    // Our engine's books, one per contract.
    OrderBook& book(SymbolId s) { return *books_[s]; }
    std::size_t contracts() const { return books_.size(); }

    void next_jiffy() { ++time_; }

    // A plain order: the entry record, then what the engine did with it.
    void add(SymbolId s, const NewOrder& o) {
        side_[o.id] = o.side;
        order(s, o.id, data::Activity::Entry, o.side, o.qty, o.price, o.type == OrderType::Ioc);
        recorder_.events.clear();
        book(s).add(o);
        write_events(s, o.side, data::Combination::None);
    }
    void modify(SymbolId s, OrderId id, Price price, Qty qty) {
        recorder_.events.clear();
        book(s).modify(id, price, qty);
        if (recorder_.events.empty() || recorder_.events.front().kind == Event::Kind::Rejected) {
            return; // not resting any more: NSE would have no record
        }
        order(s, id, data::Activity::Modify, side_[id], qty, price, false);
        write_events(s, side_[id], data::Combination::None);
    }
    void cancel(SymbolId s, OrderId id) {
        recorder_.events.clear();
        book(s).cancel(id);
        if (!recorder_.events.empty() && recorder_.events.front().kind == Event::Kind::Cancelled) {
            order(s, id, data::Activity::Cancel, side_[id], recorder_.events.front().qty, 0, false);
        }
    }

    // A 2-leg order: both legs are IOC orders with one order number, one per contract
    // (each with its own side). NSE logs both entries, then each leg's trades and cancels.
    void two_leg(OrderId id, SymbolId a, SymbolId b, NewOrder leg_a, NewOrder leg_b) {
        leg_a.id = leg_b.id = id;
        leg_a.type = leg_b.type = OrderType::Ioc;
        order(a, id, data::Activity::Entry, leg_a.side, leg_a.qty, leg_a.price, true, data::Combination::TwoLeg);
        recorder_.events.clear();
        book(a).add(leg_a);
        const std::vector<Event> events_a = recorder_.events;
        order(b, id, data::Activity::Entry, leg_b.side, leg_b.qty, leg_b.price, true, data::Combination::TwoLeg);
        recorder_.events.clear();
        book(b).add(leg_b);
        const std::vector<Event> events_b = recorder_.events;
        legs += 2;

        recorder_.events = events_a;
        write_events(a, leg_a.side, data::Combination::TwoLeg);
        recorder_.events = events_b;
        write_events(b, leg_b.side, data::Combination::TwoLeg);
    }

    // A spread order: two records, near and far, priced as a difference. Never matched.
    void spread(OrderId id, SymbolId near, SymbolId far, Price diff, data::Activity activity) {
        order(near, id, activity, Side::Sell, 550, diff, false, data::Combination::Spread);
        order(far, id, activity, Side::Buy, 550, diff, false, data::Combination::Spread);
        spread_records += 2;
    }

    // Writes both files; returns them.
    std::pair<std::filesystem::path, std::filesystem::path> write(const std::filesystem::path& dir) {
        // The oracle drops the final jiffy: end with a throwaway entry.
        next_jiffy();
        order(0, 99'999'999, data::Activity::Entry, Side::Buy, 1, 5, false);
        const std::filesystem::path o = dir / "FAO_Orders.txt";
        const std::filesystem::path t = dir / "FAO_Trades.txt";
        std::ofstream oo(o, std::ios::binary);
        for (const std::string& line : order_lines_) {
            oo << line << '\n';
        }
        std::ofstream to(t, std::ios::binary);
        for (const std::string& line : trade_lines_) {
            to << line << '\n';
        }
        return {o, t};
    }

    std::size_t trades = 0;
    std::size_t iocs_cancelled = 0;
    std::size_t legs = 0;
    std::size_t spread_records = 0;
    std::size_t order_records() const { return order_lines_.size(); }

private:
    void order(SymbolId s, OrderId id, data::Activity activity, Side side, Qty qty, Price price, bool ioc,
               data::Combination combination = data::Combination::None) {
        data::FoOrderLine l;
        l.order_id = id;
        l.time = kOpen + time_;
        l.side = side;
        l.activity = activity;
        l.contract = contracts_[s];
        l.qty = qty;
        l.disclosed = (id % 2 == 0) ? qty : 0; // F&O: 0 or the whole quantity
        l.price = price < 0 ? -price : price;
        l.price_negative = price < 0;
        l.ioc = ioc;
        l.combination = combination;
        l.client = 2;
        order_lines_.push_back(data::format_fo_order_line(l));
    }

    // Trades and IOC cancels from the last command, as NSE records them (same jiffy).
    // `side` is the incoming order's (a leg's side is not its order number's).
    void write_events(SymbolId s, Side side, data::Combination combination) {
        for (const Event& e : recorder_.events) {
            if (e.kind == Event::Kind::Trade) {
                const bool buy = static_cast<Side>(e.detail) == Side::Buy;
                data::FoTradeLine t;
                t.trade_id = 10'000'000'000'000'000 + ++trades;
                t.time = kOpen + time_;
                t.contract = contracts_[s];
                t.price = e.price;
                t.qty = e.qty;
                t.buy_id = buy ? e.id : e.other_id;
                t.sell_id = buy ? e.other_id : e.id;
                t.buy_client = t.sell_client = 2;
                trade_lines_.push_back(data::format_fo_trade_line(t));
            } else if (e.kind == Event::Kind::Cancelled &&
                       static_cast<CancelReason>(e.detail) == CancelReason::IocRemainder) {
                order(s, e.id, data::Activity::Cancel, side, e.qty, 0, true, combination);
                ++iocs_cancelled;
            }
        }
    }

    std::vector<data::Contract> contracts_;
    EventRecorder recorder_;
    std::vector<std::unique_ptr<OrderBook>> books_;
    std::unordered_map<OrderId, Side> side_;
    Jiffies time_ = 0;
    std::vector<std::string> order_lines_;
    std::vector<std::string> trade_lines_;
};

// Drives `w` (built on kFut, kFarFut, kCall) with 4,000 jiffies of random order flow:
// plain orders, modifies and cancels on each contract, ~3% 2-leg orders across two
// contracts, ~1% spread orders.
inline void build_fo_sample(FoSampleWriter& w, std::uint64_t seed) {
    std::vector<testkit::OrderGenerator> gens;
    for (std::uint64_t s = 0; s < w.contracts(); ++s) {
        testkit::GeneratorConfig cfg;
        cfg.iceberg_pct = 0;   // F&O has no icebergs
        cfg.market_weight = 0; // what NSE does with market remainders is CM's rule
        cfg.bad_weight = 0;    // NSE logs no rejected orders
        cfg.target_book_size = 60;
        cfg.start_mid = 100'000 + static_cast<Price>(s) * 20'000;
        gens.emplace_back(seed * 10 + s, cfg);
    }
    testkit::Rng pick(seed);
    constexpr OrderId kIdBase = 1'000'000; // plain order ids: unique across contracts
    OrderId next_multi = 50'000'000;
    OrderId next_spread = 60'000'000;
    for (int i = 0; i < 4'000; ++i) {
        w.next_jiffy();
        if (pick.percent(3)) {
            // A 2-leg order across two contracts, priced around each book's best ask
            // or bid, so some legs trade and some are cancelled.
            const auto a = static_cast<SymbolId>(pick.below(3));
            const auto b = static_cast<SymbolId>((a + 1 + pick.below(2)) % 3);
            const auto leg = [&](SymbolId s) {
                NewOrder o;
                o.side = pick.percent(50) ? Side::Buy : Side::Sell;
                const auto best = o.side == Side::Buy ? w.book(s).best_ask() : w.book(s).best_bid();
                const Price ref = best ? *best : 100'000;
                o.price = std::max<Price>(5, ref + (o.side == Side::Buy ? 1 : -1) * pick.between(-2, 2) * 5);
                o.qty = pick.between(1, 40);
                return o;
            };
            w.two_leg(next_multi++, a, b, leg(a), leg(b));
            continue;
        }
        if (pick.percent(1)) {
            const OrderId id = next_spread++;
            w.spread(id, 0, 1, pick.between(-300, 300) * 5, data::Activity::Entry);
            if (pick.percent(50)) {
                w.spread(id, 0, 1, pick.between(-300, 300) * 5, data::Activity::Modify);
            }
            continue;
        }
        const auto s = static_cast<SymbolId>(pick.below(3));
        const OrderId offset = kIdBase * (s + 1);
        testkit::Command c = gens[s].next(w.book(s).order_count());
        switch (c.kind) {
        case testkit::Command::Kind::New:
            c.order.id += offset;
            w.add(s, c.order);
            break;
        case testkit::Command::Kind::Cancel:
            w.cancel(s, c.id + offset);
            break;
        case testkit::Command::Kind::Modify:
            w.modify(s, c.id + offset, c.price, c.qty);
            break;
        }
    }
}

} // namespace nse::testing
