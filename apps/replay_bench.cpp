// replay_bench: the engine's speed on NSE's opening burst (plan sections 10.5 and 11).
//
//   replay_bench [--data-dir DIR [--segment cm|fo] | --log FILE] [--save-log FILE]
//                [--mode MODE] [--passes N] [--runs R]
//
// The workload is Mode M's engine log (src/replay/engine_log.hpp): every call Mode M made
// into the engine's books on the 09:15:00-09:15:12 burst, of the cash market (cm, the
// default: 607 books, built from the auction at 09:15) or of the F&O sample (fo: 2,288
// contracts' books, empty at 09:15; 2,209 of them get order events). Without --log, Mode M
// is run first to record it (about 15 s); --save-log keeps it for later runs. A log knows
// its own books, so --log needs no --segment.
//
// Each pass replays the log on fresh books. The 09:15 books are built before the timed
// region. One untimed pass first checks that the log reproduces Mode M's trades,
// instrument by instrument (same hashes), so the timed work is the real work.
//
// MODE:
//   throughput (default)  R runs of N passes, wall clock per pass; ns per order event:
//                         the first (cold) pass, the median, and the spread. Also counts
//                         heap allocations in the timed region.
//   latency               the same passes with each event timed by the TSC: p50 ... max per
//                         event type, warm (every pass but each run's first) and cold.
//   both                  throughput, then latency.
//   cachegrind            one pass, telling cachegrind to count only the timed region:
//                         valgrind --tool=cachegrind --instr-at-start=no --cache-sim=yes
//                         --branch-sim=yes ./replay_bench --log FILE --mode cachegrind

#include "matching/order_book_impl.hpp" // BasicOrderBook<BenchListener>
#include "nse/day.hpp"
#include "nse/parse.hpp"
#include "replay/engine_log.hpp"
#include "replay/fnv.hpp"
#include "timing/alloc_counter.hpp"
#include "timing/histogram.hpp"
#include "timing/tsc.hpp"

// Cachegrind client requests (start/stop counting around the timed pass). Optional: a
// machine without valgrind's headers (CI) still builds; only --mode cachegrind needs them.
#if __has_include(<valgrind/cachegrind.h>)
#include <valgrind/cachegrind.h>
#define NSE_HAVE_CACHEGRIND 1
#else
#define CACHEGRIND_START_INSTRUMENTATION
#define CACHEGRIND_STOP_INSTRUMENTATION
#define NSE_HAVE_CACHEGRIND 0
#endif

#include <algorithm>
#include <array>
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
using nse::replay::EngineLog;
using Op = EngineCommand::Op;

namespace {

// Counts trades; optionally hashes them per instrument, as Mode M does.
class BenchListener final : public Listener {
public:
    bool hashing = false;
    SymbolId symbol = 0;
    std::size_t trades = 0;
    std::size_t rejected = 0;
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
};

// One NSE order event's engine calls, [begin, end) in the timed commands.
struct EventSpan {
    std::size_t begin = 0;
    std::size_t end = 0;
    Activity activity = Activity::Entry;
};

struct Workload {
    std::vector<EngineCommand> setup; // the 09:15 books
    std::vector<EngineCommand> timed; // everything after
    std::vector<EventSpan> events;    // all NSE events, including those with no engine call
    std::size_t resync_commands = 0;  // re-syncs after a Mode M difference: timed in
                                      // throughput, left out of per-event latency
};

Workload split(const std::vector<EngineCommand>& log) {
    Workload w;
    const auto first_event = std::find_if(log.begin(), log.end(), [](const EngineCommand& c) {
        return c.op != Op::ResetBook && c.op != Op::InsertResting;
    });
    w.setup.assign(log.begin(), first_event);
    w.timed.assign(first_event, log.end());
    std::size_t begin = 0;
    for (std::size_t i = 0; i < w.timed.size(); ++i) {
        const EngineCommand& c = w.timed[i];
        if (c.op == Op::ResetBook && begin == i) {
            // A re-sync between two events: ResetBook and its inserts, not part of an event.
            std::size_t j = i + 1;
            while (j < w.timed.size() && w.timed[j].op == Op::InsertResting) {
                ++j;
            }
            w.resync_commands += j - i;
            i = j - 1;
            begin = j;
        } else if (c.op == Op::EndEvent) {
            w.events.push_back({begin, i, c.activity});
            begin = i + 1;
        }
    }
    return w;
}

class Books {
public:
    Books(const std::vector<Price>& ticks, BenchListener& listener) : ticks_(ticks), listener_(listener) {
        books_.resize(ticks.size());
    }

    void apply(const EngineCommand& c) {
        listener_.symbol = c.symbol;
        switch (c.op) {
        case Op::ResetBook:
            // Reuse the book and the memory it has grown, as a running engine would.
            if (books_[c.symbol]) {
                books_[c.symbol]->reset();
            } else {
                books_[c.symbol] = std::make_unique<Book>(listener_, ticks_[c.symbol]);
            }
            break;
        case Op::InsertResting:
            books_[c.symbol]->insert_resting(c.id, c.side, c.price, c.qty, c.disclosed, c.shown);
            break;
        case Op::Add: books_[c.symbol]->add(c.order); break;
        case Op::Modify: books_[c.symbol]->modify(c.id, c.price, c.qty, c.disclosed); break;
        case Op::Cancel: books_[c.symbol]->cancel(c.id); break;
        case Op::RemoveResting: books_[c.symbol]->remove_resting(c.id); break;
        case Op::AddLeg: books_[c.symbol]->add_leg(c.order, c.qty); break;
        case Op::EndEvent: break;
        }
    }
    // In a burst the next message has already arrived while this one is processed:
    // start loading what it will look up first (Stage 3, change 6), skipping the
    // end-of-event marker between them.
    void apply(const std::vector<EngineCommand>& commands, std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            std::size_t next = i + 1;
            if (next < commands.size() && commands[next].op == Op::EndEvent) {
                ++next;
            }
            if (next < commands.size()) {
                prefetch(commands[next]);
            }
            apply(commands[i]);
        }
    }

    // always_inline: an out-of-line function that only prefetches is deleted by GCC
    // as "pure" (see OrderIndex::prefetch).
    [[gnu::always_inline]] void prefetch(const EngineCommand& c) const noexcept {
        const Book* book = books_[c.symbol].get();
        if (book == nullptr) {
            return;
        }
        switch (c.op) {
        case Op::Add:
        case Op::AddLeg: book->prefetch(c.order.id); break;
        case Op::Modify:
        case Op::Cancel:
        case Op::RemoveResting:
        case Op::InsertResting: book->prefetch(c.id); break;
        case Op::ResetBook:
        case Op::EndEvent: break;
        }
    }
    void apply(const std::vector<EngineCommand>& commands) { apply(commands, 0, commands.size()); }

private:
    const std::vector<Price>& ticks_;
    BenchListener& listener_;
    // The book knows its listener's concrete (final) type, so every event is a direct
    // call the compiler can inline, not a virtual call (Stage 3, change 4).
    using Book = BasicOrderBook<BenchListener>;
    std::vector<std::unique_ptr<Book>> books_;
};

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

// ------------------------------------------------------------------ throughput

struct Pass {
    double ns = 0;
    std::size_t allocations = 0;
};

// Every pass starts with the setup commands, whose ResetBook empties each book
// (keeping its memory) before the 09:15 book is built again.
Pass throughput_pass(Books& books, const Workload& w) {
    books.apply(w.setup);
    Pass p;
    const timing::AllocationScope allocations;
    const auto t0 = std::chrono::steady_clock::now();
    books.apply(w.timed);
    const auto t1 = std::chrono::steady_clock::now();
    p.allocations = allocations.count();
    p.ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    return p;
}

void throughput(const EngineLog& log, const Workload& w, int runs, int passes) {
    BenchListener listener;
    Books books(log.ticks, listener);
    const Pass cold = throughput_pass(books, w);
    std::vector<double> run_medians;
    std::vector<double> all;
    std::size_t warm_allocations = 0; // worst pass after the first
    for (int r = 0; r < runs; ++r) {
        std::vector<double> ns;
        for (int p = 0; p < passes; ++p) {
            const Pass x = throughput_pass(books, w);
            ns.push_back(x.ns);
            warm_allocations = std::max(warm_allocations, x.allocations);
        }
        run_medians.push_back(median(ns));
        all.insert(all.end(), ns.begin(), ns.end());
    }
    const auto per_event = [&](double ns) { return ns / static_cast<double>(w.events.size()); };
    std::printf("\nthroughput (ns per order event; wall clock per pass, no per-event timer)\n");
    std::printf("  first pass (cold)                 %8.1f\n", per_event(cold.ns));
    std::printf("  median pass, %d runs x %d passes   %8.1f\n", runs, passes, per_event(median(run_medians)));
    std::printf("  spread of the run medians          %8.1f .. %.1f\n",
                per_event(*std::min_element(run_medians.begin(), run_medians.end())),
                per_event(*std::max_element(run_medians.begin(), run_medians.end())));
    std::printf("  fastest / slowest pass             %8.1f .. %.1f\n", per_event(*std::min_element(all.begin(), all.end())),
                per_event(*std::max_element(all.begin(), all.end())));
    std::printf("  median pass, total                 %8.2f ms\n", median(run_medians) / 1e6);
    const std::size_t max_allocations = std::max(cold.allocations, warm_allocations);
    std::printf("  heap allocations in a pass         %8zu (%.2f per event, worst pass)\n", max_allocations,
                static_cast<double>(max_allocations) / static_cast<double>(w.events.size()));
    std::printf("    first pass / worst later pass    %8zu / %zu (the first grows the books' memory)\n",
                cold.allocations, warm_allocations);
}

// ------------------------------------------------------------------ latency

enum Kind : std::size_t { kAll, kEntry, kAggressive, kModify, kCancel, kKinds };
constexpr std::array<const char*, kKinds> kKindNames = {"all events", "entry, no trade", "entry that traded",
                                                        "modify", "cancel"};

struct Latencies {
    std::array<timing::Histogram, kKinds> h{};
};

void latency_pass(Books& books, const Workload& w, const BenchListener& listener, Latencies& out) {
    books.apply(w.setup);
    std::size_t next_resync = 0; // re-syncs are applied between events, untimed
    for (const EventSpan& ev : w.events) {
        // Any re-sync commands before this event's first call (outside the timer).
        for (std::size_t i = next_resync; i < ev.begin; ++i) {
            books.apply(w.timed[i]);
        }
        next_resync = ev.end + 1;
        if (ev.begin == ev.end) {
            continue; // no engine call (a stop-loss parked, a cancel of a finished order)
        }
        const std::size_t trades_before = listener.trades;
        const std::uint64_t t0 = timing::start();
        books.apply(w.timed, ev.begin, ev.end);
        const std::uint64_t t1 = timing::stop();
        const std::uint64_t d = t1 - t0;
        out.h[kAll].record(d);
        switch (ev.activity) {
        case Activity::Entry: out.h[listener.trades != trades_before ? kAggressive : kEntry].record(d); break;
        case Activity::Modify: out.h[kModify].record(d); break;
        case Activity::Cancel: out.h[kCancel].record(d); break;
        }
    }
}

void print_latencies(const char* title, const Latencies& l, const timing::Calibration& cal) {
    std::printf("\n%s\n", title);
    std::printf("  %-18s %8s %7s %7s %7s %7s %7s %8s\n", "event type", "events", "p50", "p90", "p99", "p99.9",
                "mean", "max");
    for (std::size_t k = 0; k < kKinds; ++k) {
        const timing::Histogram& h = l.h[k];
        const auto ns = [&](std::uint64_t ticks) { return cal.to_ns(ticks); };
        std::printf("  %-18s %8llu %7.0f %7.0f %7.0f %7.0f %7.0f %8.0f\n", kKindNames[k],
                    static_cast<unsigned long long>(h.count()), ns(h.percentile(50)), ns(h.percentile(90)),
                    ns(h.percentile(99)), ns(h.percentile(99.9)), h.mean() / cal.ticks_per_ns, ns(h.max()));
    }
}

void latency(const EngineLog& log, const Workload& w, int runs, int passes, const timing::Calibration& cal) {
    BenchListener listener;
    Books books(log.ticks, listener);
    Latencies cold;
    Latencies warm;
    for (int r = 0; r < runs; ++r) {
        for (int p = 0; p < passes; ++p) {
            latency_pass(books, w, listener, r == 0 && p == 0 ? cold : warm);
        }
    }
    const std::size_t untimed = static_cast<std::size_t>(std::count_if(
        w.events.begin(), w.events.end(), [](const EventSpan& e) { return e.begin == e.end; }));
    std::printf("\nlatency per event, ns (TSC; each value includes the timer's own cost; %zu events with no\n"
                "engine call are left out, and %zu re-sync calls are applied untimed between events)\n",
                untimed, w.resync_commands);
    print_latencies("  cold: the very first pass", cold, cal);
    print_latencies("  warm: every later pass, merged", warm, cal);
}

// ------------------------------------------------------------------ cachegrind

void cachegrind_pass(const EngineLog& log, const Workload& w) {
    BenchListener listener;
    Books books(log.ticks, listener);
    books.apply(w.setup); // a first, untimed pass, so the books have grown their memory
    books.apply(w.timed);
    listener.trades = 0;
    books.apply(w.setup);
    CACHEGRIND_START_INSTRUMENTATION;
    books.apply(w.timed);
    CACHEGRIND_STOP_INSTRUMENTATION;
    std::printf("cachegrind: one warm pass (the second) of %zu order events, %zu trades (divide cachegrind's totals by the events)\n",
                w.events.size(), listener.trades);
}

} // namespace

int main(int argc, char** argv) {
    fs::path data_dir = default_data_dir();
    fs::path log_file;
    fs::path save_file;
    std::string mode = "throughput";
    Segment segment = Segment::Cm;
    int passes = 20;
    int runs = 5;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (arg == "--segment" && i + 1 < argc && (std::string(argv[i + 1]) == "cm" ||
                                                          std::string(argv[i + 1]) == "fo")) {
            segment = std::string(argv[++i]) == "fo" ? Segment::Fo : Segment::Cm;
        } else if (arg == "--log" && i + 1 < argc) {
            log_file = argv[++i];
        } else if (arg == "--save-log" && i + 1 < argc) {
            save_file = argv[++i];
        } else if (arg == "--mode" && i + 1 < argc) {
            mode = argv[++i];
        } else if (arg == "--passes" && i + 1 < argc) {
            passes = std::max(1, std::stoi(argv[++i]));
        } else if (arg == "--runs" && i + 1 < argc) {
            runs = std::max(1, std::stoi(argv[++i]));
        } else {
            mode = "?";
            break;
        }
    }
    if (mode != "throughput" && mode != "latency" && mode != "both" && mode != "cachegrind") {
        std::fprintf(stderr,
                     "usage: %s [--data-dir DIR [--segment cm|fo] | --log FILE] [--save-log FILE]\n"
                     "       [--mode throughput|latency|both|cachegrind] [--passes N] [--runs R]\n",
                     argv[0]);
        return 2;
    }
    try {
        EngineLog log;
        if (!log_file.empty()) {
            log = replay::load_engine_log(log_file);
        } else {
            const DataFiles files = find_data_files(data_dir, segment);
            const Day day = load_day(files.orders, files.trades, segment);
            log = replay::record_engine_log(
                day, segment == Segment::Cm ? load_bhavcopy(files.bhavcopy) : std::vector<BhavRow>{});
        }
        if (!save_file.empty()) {
            replay::save_engine_log(log, save_file);
            std::printf("saved the engine log to %s\n", save_file.c_str());
        }
        const Workload w = split(log.commands);

        if (mode == "cachegrind") {
            if (!NSE_HAVE_CACHEGRIND) {
                std::fprintf(stderr, "built without valgrind/cachegrind.h: install valgrind and rebuild\n");
                return 2;
            }
            cachegrind_pass(log, w);
            return 0;
        }

        // Check: the log reproduces Mode M's trades, instrument by instrument, on new
        // books and again on the same books after a reset (which the passes rely on).
        BenchListener check;
        check.hashing = true;
        Books verify(log.ticks, check);
        std::size_t wrong = 0;
        bool ok = true;
        for (int round = 0; round < 2; ++round) {
            check.trades = 0;
            check.hashes.assign(log.ticks.size(), replay::kFnvOffset);
            verify.apply(w.setup);
            verify.apply(w.timed);
            for (std::size_t s = 0; s < log.ticks.size(); ++s) {
                wrong += check.hashes[s] != log.expected_hashes[s];
            }
            ok = ok && check.trades == log.expected_trades;
        }
        ok = ok && wrong == 0 && check.rejected == 0;
        std::printf("workload: %zu order events, %zu engine calls (+%zu to build the 09:15 books), %zu trades\n",
                    w.events.size(), w.timed.size() - w.events.size(), w.setup.size(), check.trades);
        std::printf("check: %s (instruments with a different trade hash: %zu, rejections: %zu)\n",
                    ok ? "PASS" : "FAIL", wrong, check.rejected);
        if (!ok) {
            return 1;
        }

        const timing::Calibration cal = timing::calibrate();
        std::printf("timer: TSC %.3f GHz; a start/stop pair costs %llu ticks (%.0f ns) at best, %llu median\n",
                    cal.ticks_per_ns, static_cast<unsigned long long>(cal.overhead_min), cal.to_ns(cal.overhead_min),
                    static_cast<unsigned long long>(cal.overhead_median));

        if (mode == "throughput" || mode == "both") {
            throughput(log, w, runs, passes);
        }
        if (mode == "latency" || mode == "both") {
            latency(log, w, runs, passes, cal);
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "replay_bench: %s\n", e.what());
        return 2;
    }
}
