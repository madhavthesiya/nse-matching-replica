// replay_bench: the speed baseline (plan section 10.5) for Stage 3.
//
//   replay_bench [--data-dir DIR] [--passes N] [--runs R]
//
// Mode M is run once, untimed, recording every call it makes into the engine's books
// (EngineCommand). The timed part replays only those calls on fresh books: the engine's
// own work on the 09:15:00-09:15:12 burst, without the NSE adapter, the oracle or the
// comparisons. The 09:15 books are rebuilt before each pass, outside the timed region.
//
// Before timing, one pass with a hashing listener must reproduce Mode M's trades exactly
// (same per-instrument hashes as tests/golden/mode-m.csv), so the benchmark is known to do
// the real work.
//
// Reported: the first pass (cold caches: books just built, nothing warm) and, over R runs
// of N passes, the median pass and the spread across runs, in ns per order event.
// Stage 3 adds per-event latency percentiles with the CPU's cycle counter.

#include "matching/order_book.hpp"
#include "nse/day.hpp"
#include "nse/parse.hpp"
#include "replay/fnv.hpp"
#include "replay/matching_replay.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace nse;
using namespace nse::data;
using nse::replay::EngineCommand;

namespace {

// Counts trades; optionally hashes them per instrument, as Mode M does.
class BenchListener final : public Listener {
public:
    bool hashing = false;
    SymbolId symbol = 0;
    std::size_t trades = 0;
    std::vector<std::uint64_t> hashes;

    void on_accepted(OrderId) override {}
    void on_rejected(OrderId, RejectReason) override { ++rejected; }
    void on_trade(const Trade& t) override {
        ++trades;
        if (hashing) {
            const bool buy = t.aggressor_side == Side::Buy;
            for (const std::uint64_t v : {buy ? t.aggressor_id : t.resting_id, buy ? t.resting_id : t.aggressor_id,
                                          static_cast<std::uint64_t>(t.price), static_cast<std::uint64_t>(t.qty)}) {
                hashes[symbol] = replay::fnv_mix(hashes[symbol], v);
            }
        }
    }
    void on_cancelled(OrderId, Qty, CancelReason) override {}
    void on_modified(OrderId, Price, Qty, bool) override {}

    std::size_t rejected = 0;
};

struct Workload {
    std::vector<EngineCommand> setup; // the 09:15 books (initial re-sync of every instrument)
    std::vector<EngineCommand> timed; // everything after
    std::size_t events = 0;
};

Workload split(const std::vector<EngineCommand>& log) {
    Workload w;
    const auto first_event = std::find_if(log.begin(), log.end(), [](const EngineCommand& c) {
        return c.op != EngineCommand::Op::ResetBook && c.op != EngineCommand::Op::InsertResting;
    });
    w.setup.assign(log.begin(), first_event);
    w.timed.assign(first_event, log.end());
    w.events = static_cast<std::size_t>(std::count_if(
        w.timed.begin(), w.timed.end(), [](const EngineCommand& c) { return c.op == EngineCommand::Op::EndEvent; }));
    return w;
}

class Bench {
public:
    Bench(const std::vector<Price>& ticks, BenchListener& listener) : ticks_(ticks), listener_(listener) {
        books_.resize(ticks.size());
    }

    void apply(const std::vector<EngineCommand>& commands) {
        for (const EngineCommand& c : commands) {
            listener_.symbol = c.symbol;
            switch (c.op) {
            case EngineCommand::Op::ResetBook:
                books_[c.symbol] = std::make_unique<OrderBook>(listener_, ticks_[c.symbol]);
                break;
            case EngineCommand::Op::InsertResting:
                books_[c.symbol]->insert_resting(c.id, c.side, c.price, c.qty, c.disclosed, c.shown);
                break;
            case EngineCommand::Op::Add: books_[c.symbol]->add(c.order); break;
            case EngineCommand::Op::Modify: books_[c.symbol]->modify(c.id, c.price, c.qty, c.disclosed); break;
            case EngineCommand::Op::Cancel: books_[c.symbol]->cancel(c.id); break;
            case EngineCommand::Op::RemoveResting: books_[c.symbol]->remove_resting(c.id); break;
            case EngineCommand::Op::EndEvent: break;
            }
        }
    }

private:
    const std::vector<Price>& ticks_;
    BenchListener& listener_;
    std::vector<std::unique_ptr<OrderBook>> books_;
};

double time_pass(const std::vector<Price>& ticks, const Workload& w, BenchListener& listener) {
    Bench bench(ticks, listener);
    bench.apply(w.setup); // outside the timed region
    const auto t0 = std::chrono::steady_clock::now();
    bench.apply(w.timed);
    const auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(t1 - t0).count();
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

} // namespace

int main(int argc, char** argv) {
    fs::path data_dir = default_data_dir();
    int passes = 20;
    int runs = 5;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (arg == "--passes" && i + 1 < argc) {
            passes = std::max(1, std::stoi(argv[++i]));
        } else if (arg == "--runs" && i + 1 < argc) {
            runs = std::max(1, std::stoi(argv[++i]));
        } else {
            std::fprintf(stderr, "usage: %s [--data-dir DIR] [--passes N] [--runs R]\n", argv[0]);
            return 2;
        }
    }
    try {
        const DataFiles files = find_data_files(data_dir);
        const Day day = load_day(files.orders, files.trades);
        const auto bhav = load_bhavcopy(files.bhavcopy);
        std::vector<EngineCommand> log;
        const replay::MatchingReport m = replay::run_matching(day, bhav, {}, &log);
        const std::vector<Price> ticks = replay::engine_tick_sizes(day);
        const Workload w = split(log);

        // Check: the replayed commands give Mode M's trades, instrument by instrument.
        BenchListener check;
        check.hashing = true;
        check.hashes.assign(ticks.size(), replay::kFnvOffset);
        Bench verify(ticks, check);
        verify.apply(w.setup);
        verify.apply(w.timed);
        std::size_t wrong = 0;
        std::size_t mode_m_trades = 0;
        for (SymbolId s = 0; s < ticks.size(); ++s) {
            wrong += check.hashes[s] != m.instruments[s].our_trades_hash;
            mode_m_trades += m.instruments[s].our_trades;
        }
        std::printf("workload: %zu order events, %zu engine commands (+%zu to build the 09:15 books), %zu trades\n",
                    w.events, w.timed.size() - w.events, w.setup.size(), check.trades);
        std::printf("check: %s (trades %zu vs Mode M %zu, instruments with a different trade hash %zu, "
                    "rejections %zu)\n",
                    wrong == 0 && check.trades == mode_m_trades && check.rejected == 0 ? "PASS" : "FAIL",
                    check.trades, mode_m_trades, wrong, check.rejected);
        if (wrong != 0 || check.trades != mode_m_trades || check.rejected != 0) {
            return 1;
        }

        BenchListener listener;
        const double cold = time_pass(ticks, w, listener);
        std::vector<double> run_medians;
        std::vector<double> all;
        for (int r = 0; r < runs; ++r) {
            std::vector<double> pass_ns;
            for (int p = 0; p < passes; ++p) {
                pass_ns.push_back(time_pass(ticks, w, listener));
            }
            run_medians.push_back(median(pass_ns));
            all.insert(all.end(), pass_ns.begin(), pass_ns.end());
        }
        const auto per_event = [&](double ns) { return ns / static_cast<double>(w.events); };
        std::printf("\nthroughput (ns per order event; wall clock, steady_clock)\n");
        std::printf("  first pass (cold)                 %8.1f\n", per_event(cold));
        std::printf("  median pass, %d runs x %d passes   %8.1f\n", runs, passes, per_event(median(run_medians)));
        std::printf("  spread of the run medians          %8.1f .. %.1f\n",
                    per_event(*std::min_element(run_medians.begin(), run_medians.end())),
                    per_event(*std::max_element(run_medians.begin(), run_medians.end())));
        std::printf("  fastest / slowest pass             %8.1f .. %.1f\n",
                    per_event(*std::min_element(all.begin(), all.end())),
                    per_event(*std::max_element(all.begin(), all.end())));
        std::printf("  median pass, total                 %8.2f ms\n", median(run_medians) / 1e6);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "replay_bench: %s\n", e.what());
        return 2;
    }
}
