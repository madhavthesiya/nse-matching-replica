// replicate: replays the NSE sample day.
//
//   replicate --mode O|A|M [--data-dir DIR] [--without RULE]...
//   replicate --segment fo --mode O|M [--data-dir DIR] [--without RULE]...
//   replicate --report DIR [--machine FILE] [--data-dir DIR]
//
// --segment picks the cash market (cm, the default) or the F&O sample (fo). F&O has no
// pre-open, so no Mode A.
// DIR defaults to $NSE_DATA_DIR, else ~/data/nse. --without turns off one of Mode M's
// inferred rules, to show what it is worth: self-trade, market-protection or
// market-protection-min (the minimum absolute band only); for F&O also multi-leg (every
// leg sent as its own IOC order). --with fo-market-protection applies CM's market price
// band to F&O too, to show the sample has no such F&O band.
//
// --report runs all three modes on CM, and Modes O and M on the F&O sample, and writes
// DIR/replication.json (every difference classified, plan section 10.5; F&O in its own
// "fo" object) and the golden files in DIR/golden/. It needs both samples. FILE, if
// given, is scripts/machine_info.sh output, embedded in the JSON.
//
// Mode O applies NSE's own trades to the order books and checks the result is
// consistent (src/replay/oracle.hpp). Mode A computes the opening auction ourselves
// and compares it with NSE's (src/replay/auction_replay.hpp). Mode M follows.
// Exit status: 0 when every check passes, 1 when any fails, 2 on bad usage.

#include "nse/day.hpp"
#include "nse/parse.hpp"
#include "replay/auction_replay.hpp"
#include "replay/matching_replay.hpp"
#include "replay/oracle.hpp"
#include "replay/report.hpp"

#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using namespace nse;
using namespace nse::data;

namespace {

int usage(const char* argv0) {
    std::fprintf(stderr,
                 "usage: %s --mode O|A|M [--data-dir DIR] [--without RULE]...\n"
                 "       %s --segment fo --mode O|M [--data-dir DIR] [--without RULE]...\n"
                 "       %s --report DIR [--machine FILE] [--data-dir DIR]\n"
                 "  RULE (Mode M): self-trade, market-protection, market-protection-min\n"
                 "  F&O Mode M also takes --without multi-leg and --with fo-market-protection\n",
                 argv0, argv0, argv0);
    return 2;
}

void line(const char* label, std::size_t value) { std::printf("  %-48s %zu\n", label, value); }

void jiffies(const char* label, Jiffies value) {
    std::printf("  %-48s %lld jiffies (%.2f ms)\n", label, static_cast<long long>(value),
                1000.0 * static_cast<double>(value) / static_cast<double>(kJiffiesPerSecond));
}

void print_pre_open(const replay::OracleReport& r);
void print_regular(const replay::OracleReport& r);

void print_report(const replay::OracleReport& r, Segment segment, double ms) {
    const bool fo = segment == Segment::Fo;
    std::printf("Mode O (oracle replay): NSE's own trades applied to our books\n");
    std::printf("segment: %s\n", fo ? "F&O (books start empty at 09:15, no pre-open)" : "CM");
    std::printf("replay time: %.0f ms\n", ms);
    std::printf("window end (last regular-market jiffy, dropped): %s\n",
                format_time_of_day(r.window_end).c_str());

    if (fo) {
        std::printf("\n== F&O orders\n");
        line("multi-leg entry records (2-leg and 3-leg legs)", r.multi_leg_entries);
        line("  leg stopped while its book still crossed", r.legs_stopped_crossing);
        line("multi-leg orders (rules/multi-leg-orders.md)", r.multi_leg_orders);
        line("  traded nothing", r.multi_leg_orders - r.multi_leg_full - r.multi_leg_partial -
                                     r.multi_leg_rule_failures);
        line("  traded every unit", r.multi_leg_full);
        line("  traded some units, not all (not all-or-none)", r.multi_leg_partial);
        line("  a leg could trade alone, the order didn't", r.multi_leg_not_independent);
        line("  whole lots decide the fills", r.multi_leg_lot_decided);
        line("  fills differ from the multi-leg rule", r.multi_leg_rule_failures);
        line("spread-order records (kept out of the books)", r.spread_records);
        line("  trades with a spread leg", r.spread_fills);
    } else {
        print_pre_open(r);
    }
    print_regular(r);
}

void print_pre_open(const replay::OracleReport& r) {
    std::printf("\n== Pre-open and auction\n");
    line("pre-open order events", r.po_events);
    line("auction trades", r.po_auction_trades);
    line("market -> limit modifies (incl. post-auction)", r.po_conversions);
    line("orders carried into the 09:15 books", r.carried_orders);
    line("  of which still market (priced at prev close)", r.carried_still_market);
    line("  refused by the 09:15 book", r.carry_refused);
    line("resting orders at 09:15:00", r.resting_orders_at_open);
    std::printf("  %-48s %016llx\n", "book hash at 09:15:00",
                static_cast<unsigned long long>(r.book_hash_at_open));
}

void print_regular(const replay::OracleReport& r) {
    std::printf("\n== Regular market\n");
    line("order events replayed", r.rm_events);
    line("order events in the final jiffy (dropped)", r.rm_events_final_jiffy);
    line("trades considered", r.rm_trades_considered);
    line("trades applied", r.rm_trades_applied);
    line("  of which between carried orders, at 09:15", r.rm_trades_at_open);
    line("  of which sweep tails past the horizon", r.rm_trades_sweep_tail);
    line("trades caused at/after the cut (dropped)", r.rm_trades_boundary);
    jiffies("largest delay from event to its first fill", r.max_first_fill_lag);
    jiffies("largest delay from event to its last fill", r.max_trade_lag);
    line("IOC remainders", r.ioc_remainders);
    line("  cancelled by a later cancel record", r.ioc_remainders_cancelled);
    line("IOC stopped while the book still crossed its price:", r.ioc_stopped_resting_cancelled + r.ioc_stopped_incoming_cancelled);
    line("  crossing orders cancelled by NSE at once", r.ioc_stopped_resting_cancelled);
    line("  crossing orders stay (incoming cancelled)", r.ioc_stopped_incoming_cancelled);
    line("market-order remainders cancelled (counter orders left)", r.market_remainders);
    line("  with NSE's cancel record", r.market_remainders_referenced);
    line("market-order remainders resting in the book", r.market_remainders_rested);
    line("self-trade preventions (resting side cancelled)", r.self_trade_events);
    line("  resting orders cancelled", r.self_trade_cancels);
    jiffies("  largest arrival-to-cancel delay", r.max_self_trade_lag);
    line("fills of resting icebergs (showing less than all)", r.iceberg_fills);
    line("  bigger than the slice, others waiting", r.fills_over_visible);
    line("  bigger than the slice, alone at its price", r.fills_over_visible_alone);
    line("  shown slice used up, next slice shown", r.iceberg_replenishments);
    line("stop-loss orders parked", r.stop_loss_parked);
    line("  triggered (repeated entry record)", r.stop_loss_trigger_records);
    line("  traded with no trigger record", r.stop_loss_activated);
    line("orders parked at the end", r.parked_at_end);
    line("resting orders at the end", r.resting_orders_at_end);
    std::printf("  %-48s %016llx\n", "book hash at the end",
                static_cast<unsigned long long>(r.book_hash_at_end));

    std::printf("\n== S2 checks (each must be 0)\n");
    line("events for an order that isn't live", r.unknown_order_events);
    line("trades with an order that isn't live", r.unknown_trade_parties);
    line("fills larger than the order", r.overfills);
    line("remainders that would cross the book", r.crossed);
    line("remainders refused by the book (other)", r.insert_refused);
    line("resting orders trading away from their price", r.resting_price_mismatches);
    line("trades with a buy/sell side mix-up", r.wrong_side);
    line("IOC remainders never cancelled", r.ioc_unresolved);
    std::printf("\nS2: %s (%zu failures)\n", r.s2_failures() == 0 ? "PASS" : "FAIL", r.s2_failures());
    for (const std::string& p : r.problems) {
        std::printf("  %s\n", p.c_str());
    }
}

void print_auction(const replay::AuctionReport& r, double ms) {
    std::printf("Mode A (auction replay): our opening auction vs NSE's\n");
    std::printf("replay time: %.0f ms (includes two oracle runs)\n", ms);

    std::printf("\n== Equilibrium price (S3)\n");
    line("instruments with pre-open orders", r.instruments_with_orders);
    line("NSE auctions (instruments with auction trades)", r.nse_auctions);
    line("our auctions (a price found)", r.our_auctions);
    line("same price as NSE", r.price_match);
    line("different price", r.price_mismatch);
    line("NSE traded, we found no price", r.nse_only);
    line("we found a price, NSE did not trade", r.ours_only);
    line("same total volume (of same price)", r.volume_match);
    line("price = bhavcopy open (of those checked)", r.bhav_open_match);
    line("  checked against bhavcopy", r.bhav_open_checked);
    line("max volume tied, decided by imbalance", r.decided_by_imbalance);
    line("still tied, decided by previous close", r.decided_by_prev_close);
    line("  previous close exactly midway", r.prev_close_midway);
    line("only market orders on both sides", r.only_market_orders);

    std::printf("\n== Allocation: candidate rules for market orders (instruments at the right price)\n");
    std::printf("  %-48s %10s %10s %10s\n", "rule", "orders ok", "orders bad", "exact lists");
    for (const auto& t : r.trials) {
        std::printf("  %-48s %10zu %10zu %10zu\n", t.rule, t.order_qty_match, t.order_qty_mismatch,
                    t.fill_lists_exact);
    }

    std::printf("\n== Allocation (S4), rule: %s\n", r.chosen_rule);
    line("orders NSE filled in the auction", r.orders_filled_nse);
    line("  same filled quantity from us", r.order_qty_match);
    line("orders with a different filled quantity", r.order_qty_mismatch);
    line("instruments compared fill by fill", r.fill_lists_compared);
    line("  identical fill list, in order", r.fill_lists_exact);

    std::printf("\n== 09:15 book from our auction (oracle re-run)\n");
    std::printf("  %-48s %016llx\n", "book hash at 09:15:00 (ours)",
                static_cast<unsigned long long>(r.oracle.book_hash_at_open));
    std::printf("  %-48s %016llx\n", "book hash at 09:15:00 (Mode O, NSE's auction)",
                static_cast<unsigned long long>(r.mode_o_hash_at_open));
    std::printf("  %-48s %s\n", "identical", r.book_at_open_identical ? "yes" : "no");
    line("S2 failures in the rest of the replay", r.oracle.s2_failures());

    const bool pass = r.s3_failures() == 0 && r.s4_failures() == 0 && r.book_at_open_identical &&
                      r.oracle.s2_failures() == 0;
    std::printf("\nS3: %s (%zu failures)   S4: %s (%zu failures)   09:15 book: %s\n",
                r.s3_failures() == 0 ? "PASS" : "FAIL", r.s3_failures(),
                r.s4_failures() == 0 ? "PASS" : "FAIL", r.s4_failures(),
                r.book_at_open_identical ? "IDENTICAL" : "DIFFERENT");
    std::printf("Mode A overall: %s\n", pass ? "PASS" : "FAIL");
    for (const std::string& p : r.problems) {
        std::printf("  %s\n", p.c_str());
    }
    for (const std::string& p : r.oracle.problems) {
        std::printf("  oracle: %s\n", p.c_str());
    }
}

double pct(std::size_t part, std::size_t whole) {
    return whole == 0 ? 0.0 : 100.0 * static_cast<double>(part) / static_cast<double>(whole);
}

void print_matching(const replay::MatchingReport& r, const replay::MatchingRules& rules, Segment segment,
                    double ms) {
    const bool fo = segment == Segment::Fo;
    std::printf("Mode M (matching replay): our engine decides every regular-market trade\n");
    std::printf("segment: %s\n", fo ? "F&O (books start empty at 09:15, no pre-open)" : "CM");
    std::printf("replay time: %.0f ms (includes the lockstep oracle)\n", ms);
    std::printf("rules: self-trade prevention %s; market price protection ", rules.self_trade_prevention ? "on" : "off");
    if (fo && !rules.market_protection_fo) {
        std::printf("off (F&O shows none)\n");
    } else if (rules.market_protection_pct > 0) {
        std::printf("%lld%%, at least %lld paise\n", static_cast<long long>(rules.market_protection_pct),
                    static_cast<long long>(rules.market_protection_min));
    } else {
        std::printf("off\n");
    }
    if (fo) {
        std::printf("rules: multi-leg orders %s\n",
                    rules.multi_leg ? "by the multi-leg rule" : "off (every leg its own IOC order)");
    }

    std::printf("\n== Trades\n");
    line("NSE trades in the window", r.nse_trades);
    std::printf("  %-48s %zu (%.2f%%)\n", "matched before each instrument's first difference",
                r.trades_matched_before_divergence, pct(r.trades_matched_before_divergence, r.nse_trades));
    std::printf("  %-48s %zu (%.2f%%)\n", "matched with re-sync", r.trades_matched,
                pct(r.trades_matched, r.nse_trades));
    line("instruments with NSE trades", r.instruments_traded);
    line("  never diverged", r.instruments_never_diverged);

    std::printf("\n== Trades by kind (NSE, matched before divergence, matched with re-sync)\n");
    for (std::size_t k = 0; k < r.nse_trades_by_kind.size(); ++k) {
        std::printf("  %-48s %6zu %8zu %8zu\n", replay::to_string(static_cast<replay::TradeKind>(k)),
                    r.nse_trades_by_kind[k], r.trades_matched_before_divergence_by_kind[k],
                    r.trades_matched_by_kind[k]);
    }
    if (fo) {
        line("multi-leg leg entries", r.multi_leg_events);
        line("multi-leg orders sent by the multi-leg rule", r.multi_leg_orders);
        line("  traded at least one unit", r.multi_leg_orders_traded);
        line("spread-order records (kept out of the books)", r.spread_events);
    }

    std::printf("\n== Events\n");
    line("order events replayed", r.events);
    line("  with NSE trades", r.events_with_nse_trades);
    line("  with our trades", r.events_with_our_trades);
    std::printf("  %-48s %zu (%.3f%%)\n", "identical (fills and book after)", r.events_matched,
                pct(r.events_matched, r.events));
    line("different fills", r.events_fill_mismatch);
    line("same fills, different book after", r.events_book_mismatch);
    line("self-trade preventions applied (known exception)", r.self_trade_events);
    line("  resting orders removed", r.self_trade_removed);
    line("market orders sent with price protection", r.market_orders_protected);
    line("  remainders left resting (no counter orders)", r.market_remainders_rested);
    line("re-sync slices the engine refused (should be 0)", r.resync_bad_slices);

    std::printf("\n== Differences by class (events, NSE trades in them)\n");
    for (std::size_t c = 0; c < r.by_class.size(); ++c) {
        std::printf("  %-48s %6zu %8zu\n", replay::to_string(static_cast<replay::MismatchClass>(c)),
                    r.by_class[c], r.trades_by_class[c]);
    }
    std::printf("\n== Examples\n");
    for (const std::string& x : r.examples) {
        std::printf("  %s\n", x.c_str());
    }
    std::printf("\nlockstep oracle S2: %s (%zu failures)\n", r.oracle.s2_failures() == 0 ? "PASS" : "FAIL",
                r.oracle.s2_failures());
}

// Runs Modes O, A and M on CM, and Modes O and M on F&O, and writes the report and golden
// files. Exit status as for the modes: 0 only when S2, S3, S4 and S6 pass (S2 and S6 on F&O,
// and the multi-leg rule's check).
int write_report(const Day& day, const std::vector<BhavRow>& bhav, const replay::MatchingRules& rules,
                 const fs::path& data_dir, const fs::path& dir, const fs::path& machine_file) {
    std::string machine;
    if (!machine_file.empty()) {
        std::ifstream in(machine_file);
        if (!in) {
            throw std::runtime_error("cannot read " + machine_file.string());
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        machine = ss.str();
        while (!machine.empty() && (machine.back() == '\n' || machine.back() == ' ')) {
            machine.pop_back();
        }
    }
    const replay::OracleReport o = replay::run_oracle(day, bhav);
    const replay::AuctionReport a = replay::run_auction(day, bhav);
    const replay::MatchingReport m = replay::run_matching(day, bhav, rules);
    const replay::ReplicationRun run{day, o, a, m, rules};

    const DataFiles fo_files = find_data_files(data_dir, Segment::Fo);
    const Day fo_day = load_day(fo_files.orders, fo_files.trades, Segment::Fo);
    const replay::OracleReport fo_o = replay::run_oracle(fo_day, {});
    const replay::MatchingReport fo_m = replay::run_matching(fo_day, {}, rules);
    const replay::FoReplicationRun fo{fo_day, fo_o, fo_m, rules};

    fs::create_directories(dir);
    std::ofstream json(dir / "replication.json");
    json << replay::replication_json(run, machine, &fo);
    if (!json) {
        throw std::runtime_error("cannot write " + (dir / "replication.json").string());
    }
    replay::write_golden(run, dir / "golden");
    replay::write_fo_golden(fo, dir / "golden");

    const std::size_t bugs = m.engine_rejections + m.invariant_failures + m.resync_bad_slices;
    const std::size_t fo_bugs = fo_m.engine_rejections + fo_m.invariant_failures + fo_m.resync_bad_slices;
    std::printf("wrote %s and %s\n", (dir / "replication.json").c_str(), (dir / "golden").c_str());
    std::printf("CM:  S2 %s  S3 %s  S4 %s  S6 %s (engine bugs %zu)  Mode M: %zu of %zu trades before divergence\n",
                o.s2_failures() == 0 ? "PASS" : "FAIL", a.s3_failures() == 0 ? "PASS" : "FAIL",
                a.s4_failures() == 0 ? "PASS" : "FAIL", bugs == 0 ? "PASS" : "FAIL", bugs,
                m.trades_matched_before_divergence, m.nse_trades);
    std::printf("F&O: S2 %s  S6 %s (engine bugs %zu)  multi-leg rule %s (%zu failures)  Mode M: %zu of %zu "
                "trades before divergence\n",
                fo_o.s2_failures() == 0 ? "PASS" : "FAIL", fo_bugs == 0 ? "PASS" : "FAIL", fo_bugs,
                fo_o.multi_leg_rule_failures == 0 ? "PASS" : "FAIL", fo_o.multi_leg_rule_failures,
                fo_m.trades_matched_before_divergence, fo_m.nse_trades);
    const bool pass = o.s2_failures() == 0 && a.s3_failures() == 0 && a.s4_failures() == 0 && bugs == 0 &&
                      fo_o.s2_failures() == 0 && fo_bugs == 0 && fo_o.multi_leg_rule_failures == 0;
    return pass ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    fs::path data_dir = default_data_dir();
    std::string mode;
    fs::path report_dir;
    fs::path machine_file;
    Segment segment = Segment::Cm;
    replay::MatchingRules rules;
    bool rule_switch = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (arg == "--segment" && i + 1 < argc) {
            const std::string s = argv[++i];
            if (s != "cm" && s != "fo") {
                return usage(argv[0]);
            }
            segment = s == "fo" ? Segment::Fo : Segment::Cm;
        } else if (arg == "--mode" && i + 1 < argc) {
            mode = argv[++i];
        } else if (arg == "--report" && i + 1 < argc) {
            report_dir = argv[++i];
        } else if (arg == "--machine" && i + 1 < argc) {
            machine_file = argv[++i];
        } else if (arg == "--without" && i + 1 < argc) {
            rule_switch = true;
            const std::string rule = argv[++i];
            if (rule == "self-trade") {
                rules.self_trade_prevention = false;
            } else if (rule == "market-protection") {
                rules.market_protection_pct = 0;
            } else if (rule == "market-protection-min") {
                rules.market_protection_min = 0;
            } else if (rule == "multi-leg") {
                rules.multi_leg = false;
            } else {
                return usage(argv[0]);
            }
        } else if (arg == "--with" && i + 1 < argc && std::string(argv[i + 1]) == "fo-market-protection") {
            ++i;
            rule_switch = true;
            rules.market_protection_fo = true;
        } else {
            return usage(argv[0]);
        }
    }
    if (report_dir.empty() ? mode != "O" && mode != "A" && mode != "M" : !mode.empty()) {
        return usage(argv[0]);
    }
    if (segment == Segment::Fo && mode != "O" && mode != "M") {
        return usage(argv[0]); // F&O: no pre-open, so no Mode A; --report covers both segments
    }
    if (segment == Segment::Fo && rule_switch && mode != "M") {
        return usage(argv[0]);
    }
    if ((rules.market_protection_fo || !rules.multi_leg) && segment != Segment::Fo) {
        return usage(argv[0]);
    }

    try {
        const DataFiles files = find_data_files(data_dir, segment);
        const Day day = load_day(files.orders, files.trades, segment);
        const auto bhav =
            segment == Segment::Cm ? load_bhavcopy(files.bhavcopy) : std::vector<BhavRow>{};
        const auto t0 = std::chrono::steady_clock::now();
        if (!report_dir.empty()) {
            return write_report(day, bhav, rules, data_dir, report_dir, machine_file);
        }
        if (mode == "M") {
            const replay::MatchingReport report = replay::run_matching(day, bhav, rules);
            const auto t1 = std::chrono::steady_clock::now();
            print_matching(report, rules, segment, std::chrono::duration<double, std::milli>(t1 - t0).count());
            return report.oracle.s2_failures() == 0 ? 0 : 1;
        }
        if (mode == "A") {
            const replay::AuctionReport report = replay::run_auction(day, bhav);
            const auto t1 = std::chrono::steady_clock::now();
            print_auction(report, std::chrono::duration<double, std::milli>(t1 - t0).count());
            const bool pass = report.s3_failures() == 0 && report.s4_failures() == 0 &&
                              report.book_at_open_identical && report.oracle.s2_failures() == 0;
            return pass ? 0 : 1;
        }
        const replay::OracleReport report = replay::run_oracle(day, bhav);
        const auto t1 = std::chrono::steady_clock::now();
        print_report(report, segment, std::chrono::duration<double, std::milli>(t1 - t0).count());
        return report.s2_failures() == 0 ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "replicate: %s\n", e.what());
        return 2;
    }
}
