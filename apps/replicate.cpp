// replicate: replays the NSE sample day.
//
//   replicate --mode O [--data-dir DIR]     (default: $NSE_DATA_DIR, else ~/data/nse)
//
// Mode O applies NSE's own trades to the order books and checks the result is
// consistent (src/replay/oracle.hpp). Modes A (auction) and M (our matching) follow.
// Exit status: 0 when every S2 check passes, 1 when any fails, 2 on bad usage.

#include "nse/day.hpp"
#include "nse/parse.hpp"
#include "replay/oracle.hpp"

#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;
using namespace nse;
using namespace nse::data;

namespace {

int usage(const char* argv0) {
    std::fprintf(stderr, "usage: %s --mode O [--data-dir DIR]\n", argv0);
    return 2;
}

void line(const char* label, std::size_t value) { std::printf("  %-48s %zu\n", label, value); }

void jiffies(const char* label, Jiffies value) {
    std::printf("  %-48s %lld jiffies (%.2f ms)\n", label, static_cast<long long>(value),
                1000.0 * static_cast<double>(value) / static_cast<double>(kJiffiesPerSecond));
}

void print_report(const replay::OracleReport& r, double ms) {
    std::printf("Mode O (oracle replay): NSE's own trades applied to our books\n");
    std::printf("replay time: %.0f ms\n", ms);
    std::printf("window end (last regular-market jiffy, dropped): %s\n",
                format_time_of_day(r.window_end).c_str());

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
    line("market-order remainders", r.market_remainders);
    line("  referenced again later", r.market_remainders_referenced);
    line("self-trade preventions (resting side cancelled)", r.self_trade_events);
    line("  resting orders cancelled", r.self_trade_cancels);
    jiffies("  largest arrival-to-cancel delay", r.max_self_trade_lag);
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

} // namespace

int main(int argc, char** argv) {
    fs::path data_dir = default_data_dir();
    std::string mode;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (arg == "--mode" && i + 1 < argc) {
            mode = argv[++i];
        } else {
            return usage(argv[0]);
        }
    }
    if (mode != "O") {
        return usage(argv[0]);
    }

    try {
        const DataFiles files = find_data_files(data_dir);
        const Day day = load_day(files.orders, files.trades);
        const auto bhav = load_bhavcopy(files.bhavcopy);
        const auto t0 = std::chrono::steady_clock::now();
        const replay::OracleReport report = replay::run_oracle(day, bhav);
        const auto t1 = std::chrono::steady_clock::now();
        print_report(report, std::chrono::duration<double, std::milli>(t1 - t0).count());
        return report.s2_failures() == 0 ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "replicate: %s\n", e.what());
        return 2;
    }
}
