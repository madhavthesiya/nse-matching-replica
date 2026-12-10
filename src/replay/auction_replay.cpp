#include "replay/auction_replay.hpp"

#include "auction/auction.hpp"
#include "nse/parse.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_map>

namespace nse::replay {

using namespace nse::data;

namespace {

constexpr std::size_t kMaxProblems = 25;
constexpr Jiffies kNever = std::numeric_limits<Jiffies>::max();

struct NamedRule {
    auction::MarketPriority rule;
    const char* name;
};
constexpr std::array<NamedRule, 3> kRules{{
    {auction::MarketPriority::First, "market orders first"},
    {auction::MarketPriority::Last, "market orders last"},
    {auction::MarketPriority::AtPrice, "market orders as limits at the auction price"},
}};
// The rule the 09:15 book and the official S4 result use (docs/rules/auction-allocation.md).
constexpr auction::MarketPriority kChosen = auction::MarketPriority::Last;

struct Tracked {
    SymbolId symbol = 0;
    auction::Order order;
};

class AuctionReplay {
public:
    AuctionReplay(const Day& day, const std::vector<BhavRow>& bhav) : day_(day), bhav_(bhav) {
        const std::size_t n = day.instruments.size();
        prev_close_.assign(n, 0);
        open_.assign(n, 0);
        for (const BhavRow& row : bhav) {
            if (const auto id = day.instruments.find(row.symbol, row.series)) {
                prev_close_[*id] = row.prev_close;
                open_[*id] = row.open;
            }
        }
        cutoff_.assign(n, kNever);
        nse_fills_.resize(n);
        for (const TradeEvent& t : day.trades) {
            if (t.session == Session::PreOpen) {
                cutoff_[t.symbol] = std::min(cutoff_[t.symbol], t.time);
                nse_fills_[t.symbol].push_back(t);
            }
        }
    }

    AuctionReport run() {
        for (const NamedRule& rule : kRules) {
            AuctionReport::Trial trial;
            trial.rule = rule.name;
            r_.trials.push_back(trial);
            if (rule.rule == kChosen) {
                r_.chosen_rule = rule.name;
            }
        }
        const auto books = pre_open_books();
        std::vector<std::vector<auction::Fill>> ours(books.size());
        std::vector<Price> our_price(books.size(), 0);
        for (SymbolId s = 0; s < books.size(); ++s) {
            r_.instruments_with_orders += !books[s].empty();
            compare_instrument(s, books[s], ours[s], our_price[s]);
        }
        rerun_oracle(ours, our_price);
        r_.instruments.resize(books.size());
        for (SymbolId s = 0; s < books.size(); ++s) {
            InstrumentAuction& a = r_.instruments[s];
            a.price = our_price[s];
            a.fills = ours[s].size();
            for (const auction::Fill& f : ours[s]) {
                a.volume += f.qty;
                for (const std::uint64_t v : {f.buy, f.sell, static_cast<std::uint64_t>(our_price[s]),
                                              static_cast<std::uint64_t>(f.qty)}) {
                    a.fills_hash = fnv_mix(a.fills_hash, v);
                }
            }
        }
        return r_;
    }

private:
    void problem(SymbolId s, const std::string& what) {
        if (r_.problems.size() < kMaxProblems) {
            r_.problems.push_back(day_.instruments.name(s) + ": " + what);
        }
    }

    // Each instrument's pre-open orders, as they stood just before NSE's auction trades.
    // A modify that changes the price or raises the quantity takes a new priority time.
    std::vector<std::vector<auction::Order>> pre_open_books() const {
        std::unordered_map<OrderId, Tracked> live;
        for (const OrderEvent& e : day_.orders) {
            if (e.session != Session::PreOpen || e.time >= cutoff_[e.symbol]) {
                continue;
            }
            switch (e.activity) {
            case Activity::Entry:
                live[e.order_id] = Tracked{e.symbol, {e.order_id, e.side, e.market, e.price, e.qty, e.time}};
                break;
            case Activity::Modify: {
                const auto it = live.find(e.order_id);
                if (it == live.end()) {
                    break; // Mode O reports these; none exist in the sample
                }
                auction::Order& o = it->second.order;
                if (e.price != o.price || e.market != o.market || e.qty > o.qty) {
                    o.time = e.time;
                }
                o.price = e.price;
                o.market = e.market;
                o.qty = e.qty;
                break;
            }
            case Activity::Cancel:
                live.erase(e.order_id);
                break;
            }
        }
        std::vector<std::vector<auction::Order>> books(day_.instruments.size());
        for (const auto& [id, t] : live) {
            books[t.symbol].push_back(t.order);
        }
        for (auto& b : books) {
            std::sort(b.begin(), b.end(),
                      [](const auction::Order& a, const auction::Order& c) { return a.id < c.id; });
        }
        return books;
    }

    void compare_instrument(SymbolId s, const std::vector<auction::Order>& book,
                            std::vector<auction::Fill>& ours, Price& our_price) {
        const std::vector<TradeEvent>& theirs = nse_fills_[s];
        const auto eq = auction::find_equilibrium(book, prev_close_[s]);
        r_.nse_auctions += !theirs.empty();
        r_.our_auctions += eq.has_value();

        if (!eq) {
            if (!theirs.empty()) {
                ++r_.nse_only;
                problem(s, "NSE auction at " + std::to_string(theirs.front().price) + ", we find no price");
            }
            return;
        }
        if (theirs.empty()) {
            ++r_.ours_only;
            problem(s, "we find a price " + std::to_string(eq->price) + ", NSE had no auction trades");
            return;
        }
        our_price = eq->price;
        r_.decided_by_imbalance += eq->max_volume_tied > 1 && eq->candidates_tied == 1;
        r_.decided_by_prev_close += eq->candidates_tied > 1;
        r_.prev_close_midway += eq->prev_close_midway;
        r_.only_market_orders += eq->only_market_orders;

        const Price nse_price = theirs.front().price;
        if (eq->price != nse_price) {
            ++r_.price_mismatch;
            problem(s, "our price " + std::to_string(eq->price) + " (volume " + std::to_string(eq->volume) +
                           ", imbalance " + std::to_string(eq->imbalance) + ", " +
                           std::to_string(eq->candidates_tied) + " tied) vs NSE " + std::to_string(nse_price));
            return;
        }
        ++r_.price_match;
        if (open_[s] != 0) {
            ++r_.bhav_open_checked;
            r_.bhav_open_match += open_[s] == eq->price;
        }
        Qty nse_volume = 0;
        for (const TradeEvent& t : theirs) {
            nse_volume += t.qty;
        }
        if (nse_volume == eq->volume) {
            ++r_.volume_match;
        } else {
            problem(s, "same price, but volume " + std::to_string(eq->volume) + " vs NSE " +
                           std::to_string(nse_volume));
        }

        // S4 under every candidate rule; the chosen one is the official result.
        std::unordered_map<OrderId, Qty> nse_qty;
        for (const TradeEvent& t : theirs) {
            nse_qty[t.buy_id] += t.qty;
            nse_qty[t.sell_id] += t.qty;
        }
        r_.orders_filled_nse += nse_qty.size();
        ++r_.fill_lists_compared;
        for (std::size_t k = 0; k < kRules.size(); ++k) {
            const auto fills = auction::allocate(book, eq->price, eq->volume, kRules[k].rule);
            const Score sc = score(fills, theirs, nse_qty);
            AuctionReport::Trial& trial = r_.trials[k];
            trial.order_qty_match += nse_qty.size() - sc.nse_orders_wrong;
            trial.order_qty_mismatch += sc.mismatched;
            trial.fill_lists_exact += sc.exact;
            if (kRules[k].rule == kChosen) {
                ours = fills;
                r_.order_qty_match += nse_qty.size() - sc.nse_orders_wrong;
                r_.order_qty_mismatch += sc.mismatched;
                r_.fill_lists_exact += sc.exact;
                if (!sc.first_problem.empty()) {
                    problem(s, sc.first_problem);
                }
            }
        }
    }

    struct Score {
        std::size_t mismatched = 0;       // orders whose filled quantity differs (either side)
        std::size_t nse_orders_wrong = 0; // of NSE's filled orders
        bool exact = false;
        std::string first_problem;
    };

    static Score score(const std::vector<auction::Fill>& ours, const std::vector<TradeEvent>& theirs,
                       const std::unordered_map<OrderId, Qty>& nse_qty) {
        Score sc;
        std::unordered_map<OrderId, Qty> our_qty;
        for (const auction::Fill& f : ours) {
            our_qty[f.buy] += f.qty;
            our_qty[f.sell] += f.qty;
        }
        for (const auto& [id, q] : nse_qty) {
            const auto it = our_qty.find(id);
            if (it == our_qty.end() || it->second != q) {
                ++sc.mismatched;
                ++sc.nse_orders_wrong;
                if (sc.first_problem.empty()) {
                    sc.first_problem = "order " + std::to_string(id) + " filled " + std::to_string(q) +
                                       " by NSE, " + std::to_string(it == our_qty.end() ? 0 : it->second) +
                                       " by us";
                }
            }
        }
        for (const auto& [id, q] : our_qty) {
            if (!nse_qty.contains(id)) {
                ++sc.mismatched;
                if (sc.first_problem.empty()) {
                    sc.first_problem = "order " + std::to_string(id) + " filled " + std::to_string(q) +
                                       " by us, not at all by NSE";
                }
            }
        }
        sc.exact = ours.size() == theirs.size();
        for (std::size_t i = 0; sc.exact && i < ours.size(); ++i) {
            sc.exact = ours[i].buy == theirs[i].buy_id && ours[i].sell == theirs[i].sell_id &&
                       ours[i].qty == theirs[i].qty;
        }
        return sc;
    }

    // Replays the day with our auction fills in place of NSE's: if the auction is right,
    // the 09:15 book is identical to Mode O's and the regular market still passes S2.
    void rerun_oracle(const std::vector<std::vector<auction::Fill>>& ours, const std::vector<Price>& price) {
        Day mine = day_;
        mine.trades.clear();
        for (SymbolId s = 0; s < ours.size(); ++s) {
            const Jiffies start = nse_fills_[s].empty() ? 0 : nse_fills_[s].front().time;
            for (std::size_t i = 0; i < ours[s].size(); ++i) {
                TradeEvent t;
                t.time = start + static_cast<Jiffies>(i);
                t.trade_id = mine.trades.size() + 1;
                t.symbol = s;
                t.session = Session::PreOpen;
                t.price = price[s];
                t.qty = ours[s][i].qty;
                t.buy_id = ours[s][i].buy;
                t.sell_id = ours[s][i].sell;
                mine.trades.push_back(t);
            }
        }
        for (const TradeEvent& t : day_.trades) {
            if (t.session == Session::Regular) {
                mine.trades.push_back(t);
            }
        }
        std::stable_sort(mine.trades.begin(), mine.trades.end(),
                         [](const TradeEvent& a, const TradeEvent& b) { return a.time < b.time; });

        r_.mode_o_hash_at_open = run_oracle(day_, bhav_).book_hash_at_open;
        r_.oracle = run_oracle(mine, bhav_);
        r_.book_at_open_identical = r_.oracle.book_hash_at_open == r_.mode_o_hash_at_open;
    }

    const Day& day_;
    const std::vector<BhavRow>& bhav_;
    AuctionReport r_;
    std::vector<Price> prev_close_;
    std::vector<Price> open_;
    std::vector<Jiffies> cutoff_;
    std::vector<std::vector<TradeEvent>> nse_fills_;
};

} // namespace

AuctionReport run_auction(const Day& day, const std::vector<BhavRow>& bhavcopy) {
    return AuctionReplay(day, bhavcopy).run();
}

} // namespace nse::replay
