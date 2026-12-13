// Mode O (oracle replay) on F&O days.
//
// Part 1: small hand-built days for what F&O adds: multi-leg orders (one order number,
// one leg per contract), spread orders (kept out of the regular books) and the
// disclosed-quantity field (not an iceberg in F&O).
//
// Part 2: a synthetic F&O sample, the CI stand-in for NSE's file (real data never enters
// CI). Our engine matches random order flow on three contracts; every order, modify,
// cancel and trade is written in NSE's 112/124-byte F&O layout, with 2-leg and spread
// orders mixed in; the files are loaded back with load_day and replayed by Mode O. Each
// contract's book must come out exactly as the engine left it.

#include "day_builder.hpp"
#include "matching/event_recorder.hpp"
#include "matching/order_book.hpp"
#include "nse/day.hpp"
#include "nse/parse.hpp"
#include "replay/oracle.hpp"
#include "testkit/order_generator.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace nse;
using namespace nse::data;
using nse::replay::OracleReplay;
using nse::replay::OracleReport;
using nse::testing::kOpen;
namespace fs = std::filesystem;

namespace {

const Contract kFut{"HDFCBANK", "FUTSTK", "25Apr2024", 0, "FF"};
const Contract kFarFut{"HDFCBANK", "FUTSTK", "30May2024", 0, "FF"};
const Contract kCall{"HDFCBANK", "OPTSTK", "25Apr2024", 155'000, "CE"};

// A hand-built F&O day: books start empty at 09:15, no pre-open, no bhavcopy.
struct FoDay {
    Day day;

    FoDay() { day.segment = Segment::Fo; }

    SymbolId contract(const Contract& c) {
        const SymbolId id = day.instruments.intern(c.symbol, contract_series(c));
        if (id == day.contracts.size()) {
            day.contracts.push_back(c);
        }
        return id;
    }
    OrderEvent& rm(Jiffies t, OrderId id, SymbolId s, Activity a, Side side, Qty q, Price p,
                   Combination combination = Combination::None) {
        OrderEvent e;
        e.time = kOpen + t;
        e.order_id = id;
        e.symbol = s;
        e.activity = a;
        e.side = side;
        e.qty = q;
        e.price = p;
        e.ioc = combination == Combination::TwoLeg || combination == Combination::ThreeLeg;
        e.combination = combination;
        e.disclosed = q; // F&O: 0 or the whole quantity
        day.orders.push_back(e);
        return day.orders.back();
    }
    void trade(Jiffies t, SymbolId s, OrderId buy, OrderId sell, Qty q, Price p) {
        TradeEvent x;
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
    void end() { rm(1'000, 999'999, 0, Activity::Entry, Side::Buy, 1, 5); }

    OracleReport run() {
        end();
        return replay::run_oracle(day, {});
    }
    // Runs event by event; returns the report and every book at the end.
    OracleReport run(std::vector<std::vector<RestingOrder>>& books) {
        end();
        OracleReplay replay(day, {});
        replay.open();
        for (const std::size_t i : replay.regular_events()) {
            replay.step(i);
        }
        for (SymbolId s = 0; s < day.instruments.size(); ++s) {
            books.push_back(replay.book(s).snapshot());
        }
        return replay.finish();
    }
};

std::string first_problem(const OracleReport& r) {
    return r.problems.empty() ? std::string("no problems") : r.problems.front();
}

} // namespace

// --- Part 1: hand-built days ----------------------------------------------------

TEST_CASE("oracle F&O: each leg of a multi-leg order is its own order on its own contract",
          "[oracle][fo]") {
    FoDay d;
    const SymbolId fut = d.contract(kFut);
    const SymbolId call = d.contract(kCall);
    d.rm(0, 1, fut, Activity::Entry, Side::Sell, 550, 146'000);
    d.rm(1, 2, call, Activity::Entry, Side::Sell, 550, 3'000);
    // 2-leg order 10 buys both; NSE logs one entry per leg, same number, same jiffy, and
    // F&O trades carry the jiffy of the event that caused them.
    d.rm(10, 10, fut, Activity::Entry, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(10, 10, call, Activity::Entry, Side::Buy, 550, 3'000, Combination::TwoLeg);
    d.trade(10, fut, 10, 1, 550, 146'000);
    d.trade(10, call, 10, 2, 550, 3'000);

    const OracleReport r = d.run();
    INFO(first_problem(r));
    CHECK(r.s2_failures() == 0);
    CHECK(r.rm_trades_applied == 2);
    CHECK(r.multi_leg_entries == 2);
    CHECK(r.max_first_fill_lag == 0);
    CHECK(r.ioc_remainders == 0);
    CHECK(r.resting_orders_at_end == 0);
}

TEST_CASE("oracle F&O: an unfilled leg is counted apart from IOC self-trade cases",
          "[oracle][fo]") {
    FoDay d;
    const SymbolId fut = d.contract(kFut);
    const SymbolId call = d.contract(kCall);
    d.rm(0, 1, fut, Activity::Entry, Side::Sell, 550, 146'000);
    d.rm(1, 2, call, Activity::Entry, Side::Sell, 550, 3'100);
    // The future leg could fill, the call leg can't (its limit is below the ask), and
    // NSE cancels both legs: all-or-none.
    d.rm(10, 10, fut, Activity::Entry, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(10, 10, call, Activity::Entry, Side::Buy, 550, 3'000, Combination::TwoLeg);
    d.rm(11, 10, fut, Activity::Cancel, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(11, 10, call, Activity::Cancel, Side::Buy, 550, 3'000, Combination::TwoLeg);

    const OracleReport r = d.run();
    INFO(first_problem(r));
    CHECK(r.s2_failures() == 0);
    CHECK(r.ioc_remainders == 2);
    CHECK(r.ioc_remainders_cancelled == 2);
    CHECK(r.legs_stopped_crossing == 1);
    CHECK(r.ioc_stopped_incoming_cancelled == 0);
    CHECK(r.ioc_stopped_resting_cancelled == 0);
    CHECK(r.resting_orders_at_end == 2);
}

TEST_CASE("oracle F&O: spread orders stay out of the regular books", "[oracle][fo]") {
    FoDay d;
    const SymbolId near = d.contract(kFut);
    const SymbolId far = d.contract(kFarFut);
    d.rm(0, 1, near, Activity::Entry, Side::Buy, 550, 146'000);
    // A calendar spread: sell near, buy far, priced as the difference (Rs 2.05). In the
    // regular book its sell leg would cross the bid at Rs 1,460.
    d.rm(5, 20, near, Activity::Entry, Side::Sell, 550, 205, Combination::Spread);
    d.rm(5, 20, far, Activity::Entry, Side::Buy, 550, 205, Combination::Spread);
    d.rm(6, 20, near, Activity::Modify, Side::Sell, 550, -105, Combination::Spread);
    d.rm(6, 20, far, Activity::Modify, Side::Buy, 550, -105, Combination::Spread);
    d.rm(7, 2, far, Activity::Entry, Side::Sell, 550, 147'000);

    std::vector<std::vector<RestingOrder>> books;
    const OracleReport r = d.run(books);
    INFO(first_problem(r));
    CHECK(r.s2_failures() == 0);
    CHECK(r.spread_records == 4);
    CHECK(r.spread_fills == 0);
    CHECK(books[near] == std::vector<RestingOrder>{{Side::Buy, 146'000, 1, 550}});
    CHECK(books[far] == std::vector<RestingOrder>{{Side::Sell, 147'000, 2, 550}});
    CHECK(r.parked_at_end == 2); // the two spread legs
}

TEST_CASE("oracle F&O: the disclosed-quantity field is not an iceberg slice", "[oracle][fo]") {
    // Order 1 shows "50 of 200". A fill of 150 from it while order 2 waits behind it
    // breaks CM's iceberg rule; in F&O it is an ordinary fill and order 1 keeps its place.
    for (const Segment segment : {Segment::Fo, Segment::Cm}) {
        FoDay d;
        d.day.segment = segment;
        const SymbolId fut = d.contract(kFut);
        d.rm(0, 1, fut, Activity::Entry, Side::Sell, 200, 146'000).disclosed = 50;
        d.rm(1, 2, fut, Activity::Entry, Side::Sell, 100, 146'000);
        d.rm(10, 3, fut, Activity::Entry, Side::Buy, 150, 146'000);
        d.trade(10, fut, 3, 1, 150, 146'000);

        std::vector<std::vector<RestingOrder>> books;
        const OracleReport r = d.run(books);
        INFO((segment == Segment::Fo ? "F&O" : "CM"));
        CHECK(r.s2_failures() == 0);
        if (segment == Segment::Fo) {
            CHECK(r.iceberg_fills == 0);
            CHECK(r.fills_over_visible == 0);
            CHECK(books[fut] == std::vector<RestingOrder>{{Side::Sell, 146'000, 1, 50},
                                                          {Side::Sell, 146'000, 2, 100}});
        } else {
            CHECK(r.iceberg_fills == 1);
            CHECK(r.fills_over_visible == 1);
        }
    }
}

// --- Part 2: a synthetic F&O sample through the whole path -------------------------

namespace {

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() /
               ("nse_fo_oracle_test_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

// Writes what our engine does as NSE's F&O records.
class FoSampleWriter {
public:
    explicit FoSampleWriter(std::vector<Contract> contracts) : contracts_(std::move(contracts)) {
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
        order(s, o.id, Activity::Entry, o.side, o.qty, o.price, o.type == OrderType::Ioc);
        recorder_.events.clear();
        book(s).add(o);
        write_events(s, o.side, Combination::None);
    }
    void modify(SymbolId s, OrderId id, Price price, Qty qty) {
        recorder_.events.clear();
        book(s).modify(id, price, qty);
        if (recorder_.events.empty() || recorder_.events.front().kind == Event::Kind::Rejected) {
            return; // not resting any more: NSE would have no record
        }
        order(s, id, Activity::Modify, side_[id], qty, price, false);
        write_events(s, side_[id], Combination::None);
    }
    void cancel(SymbolId s, OrderId id) {
        recorder_.events.clear();
        book(s).cancel(id);
        if (!recorder_.events.empty() && recorder_.events.front().kind == Event::Kind::Cancelled) {
            order(s, id, Activity::Cancel, side_[id], recorder_.events.front().qty, 0, false);
        }
    }

    // A 2-leg order: both legs are IOC orders with one order number, one per contract
    // (each with its own side). NSE logs both entries, then each leg's trades and cancels.
    void two_leg(OrderId id, SymbolId a, SymbolId b, NewOrder leg_a, NewOrder leg_b) {
        leg_a.id = leg_b.id = id;
        leg_a.type = leg_b.type = OrderType::Ioc;
        order(a, id, Activity::Entry, leg_a.side, leg_a.qty, leg_a.price, true, Combination::TwoLeg);
        recorder_.events.clear();
        book(a).add(leg_a);
        const std::vector<Event> events_a = recorder_.events;
        order(b, id, Activity::Entry, leg_b.side, leg_b.qty, leg_b.price, true, Combination::TwoLeg);
        recorder_.events.clear();
        book(b).add(leg_b);
        const std::vector<Event> events_b = recorder_.events;
        legs += 2;

        recorder_.events = events_a;
        write_events(a, leg_a.side, Combination::TwoLeg);
        recorder_.events = events_b;
        write_events(b, leg_b.side, Combination::TwoLeg);
    }

    // A spread order: two records, near and far, priced as a difference. Never matched.
    void spread(OrderId id, SymbolId near, SymbolId far, Price diff, Activity activity) {
        order(near, id, activity, Side::Sell, 550, diff, false, Combination::Spread);
        order(far, id, activity, Side::Buy, 550, diff, false, Combination::Spread);
        spread_records += 2;
    }

    // Writes both files; returns them.
    std::pair<fs::path, fs::path> write(const fs::path& dir) {
        // The oracle drops the final jiffy: end with a throwaway entry.
        next_jiffy();
        order(0, 99'999'999, Activity::Entry, Side::Buy, 1, 5, false);
        const fs::path o = dir / "FAO_Orders.txt";
        const fs::path t = dir / "FAO_Trades.txt";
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
    void order(SymbolId s, OrderId id, Activity activity, Side side, Qty qty, Price price,
               bool ioc, Combination combination = Combination::None) {
        FoOrderLine l;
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
        order_lines_.push_back(format_fo_order_line(l));
    }

    // Trades and IOC cancels from the last command, as NSE records them (same jiffy).
    // `side` is the incoming order's (a leg's side is not its order number's).
    void write_events(SymbolId s, Side side, Combination combination) {
        for (const Event& e : recorder_.events) {
            if (e.kind == Event::Kind::Trade) {
                const bool buy = static_cast<Side>(e.detail) == Side::Buy;
                FoTradeLine t;
                t.trade_id = 10'000'000'000'000'000 + ++trades;
                t.time = kOpen + time_;
                t.contract = contracts_[s];
                t.price = e.price;
                t.qty = e.qty;
                t.buy_id = buy ? e.id : e.other_id;
                t.sell_id = buy ? e.other_id : e.id;
                t.buy_client = t.sell_client = 2;
                trade_lines_.push_back(format_fo_trade_line(t));
            } else if (e.kind == Event::Kind::Cancelled &&
                       static_cast<CancelReason>(e.detail) == CancelReason::IocRemainder) {
                order(s, e.id, Activity::Cancel, side, e.qty, 0, true, combination);
                ++iocs_cancelled;
            }
        }
    }

    std::vector<Contract> contracts_;
    EventRecorder recorder_;
    std::vector<std::unique_ptr<OrderBook>> books_;
    std::unordered_map<OrderId, Side> side_;
    Jiffies time_ = 0;
    std::vector<std::string> order_lines_;
    std::vector<std::string> trade_lines_;
};

} // namespace

TEST_CASE("oracle F&O: a synthetic sample written in NSE's layout replays to the engine's books",
          "[oracle][fo]") {
    for (const std::uint64_t seed : {1U, 2U, 3U}) {
        INFO("seed " << seed);
        FoSampleWriter w({kFut, kFarFut, kCall});
        std::vector<testkit::OrderGenerator> gens;
        for (std::uint64_t s = 0; s < w.contracts(); ++s) {
            testkit::GeneratorConfig cfg;
            cfg.iceberg_pct = 0;    // F&O has no icebergs
            cfg.market_weight = 0;  // what NSE does with market remainders is CM's rule
            cfg.bad_weight = 0;     // NSE logs no rejected orders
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
                    o.price = std::max<Price>(5, ref + (o.side == Side::Buy ? 1 : -1) *
                                                             pick.between(-2, 2) * 5);
                    o.qty = pick.between(1, 40);
                    return o;
                };
                w.two_leg(next_multi++, a, b, leg(a), leg(b));
                continue;
            }
            if (pick.percent(1)) {
                const OrderId id = next_spread++;
                w.spread(id, 0, 1, pick.between(-300, 300) * 5, Activity::Entry);
                if (pick.percent(50)) {
                    w.spread(id, 0, 1, pick.between(-300, 300) * 5, Activity::Modify);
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

        TempDir dir;
        const auto [orders, trades] = w.write(dir.path);
        const Day day = load_day(orders, trades, Segment::Fo);
        REQUIRE(day.orders.size() == w.order_records());
        REQUIRE(day.trades.size() == w.trades);
        REQUIRE(day.contracts.size() == 3);
        // The loader numbers contracts in order of first appearance; map ours to its ids.
        const Contract contracts[] = {kFut, kFarFut, kCall};
        std::vector<SymbolId> id_of(3);
        for (SymbolId s = 0; s < 3; ++s) {
            const Contract& c = contracts[s];
            const auto found = day.instruments.find(c.symbol, contract_series(c));
            REQUIRE(found.has_value());
            id_of[s] = *found;
        }

        OracleReplay replay(day, {});
        replay.open();
        for (const std::size_t i : replay.regular_events()) {
            replay.step(i);
        }
        for (SymbolId s = 0; s < 3; ++s) {
            INFO("contract " << s);
            CHECK(replay.book(id_of[s]).snapshot() == w.book(s).snapshot());
        }
        const OracleReport r = replay.finish();
        INFO(first_problem(r));
        CHECK(r.s2_failures() == 0);
        CHECK(r.rm_trades_applied == w.trades);
        CHECK(r.max_first_fill_lag == 0);
        CHECK(r.ioc_remainders == w.iocs_cancelled);
        CHECK(r.ioc_remainders_cancelled == w.iocs_cancelled);
        CHECK(r.multi_leg_entries == w.legs);
        CHECK(r.legs_stopped_crossing == 0); // our engine never stops a leg early
        CHECK(r.spread_records == w.spread_records);
        CHECK(r.spread_fills == 0);
        // The sample exercises what it is meant to.
        CHECK(w.trades > 300);
        CHECK(w.legs > 100);
        CHECK(w.spread_records > 20);
    }
}
