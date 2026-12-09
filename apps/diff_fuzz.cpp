// Long differential runs: OrderBook vs ReferenceBook over many seeds.
//
//   diff_fuzz [--seeds N] [--first-seed S] [--commands C] [--invariants]
//
// Exits 0 if every seed agrees, 1 on the first mismatch (and prints how to replay it).

#include "testkit/differential.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

std::uint64_t parse_u64(const char* text, const char* flag) {
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0') {
        std::fprintf(stderr, "bad number for %s: %s\n", flag, text);
        std::exit(2);
    }
    return value;
}

} // namespace

int main(int argc, char** argv) {
    std::uint64_t seeds = 20;
    std::uint64_t first_seed = 1;
    nse::testkit::DiffConfig cfg;
    cfg.commands = 500'000;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool has_value = i + 1 < argc;
        if (arg == "--seeds" && has_value) {
            seeds = parse_u64(argv[++i], "--seeds");
        } else if (arg == "--first-seed" && has_value) {
            first_seed = parse_u64(argv[++i], "--first-seed");
        } else if (arg == "--commands" && has_value) {
            cfg.commands = parse_u64(argv[++i], "--commands");
        } else if (arg == "--invariants") {
            cfg.check_invariants = true;
        } else {
            std::fprintf(stderr,
                         "usage: %s [--seeds N] [--first-seed S] [--commands C] [--invariants]\n",
                         argv[0]);
            return 2;
        }
    }

    const auto start = std::chrono::steady_clock::now();
    std::uint64_t total_commands = 0;
    std::uint64_t total_trades = 0;
    for (std::uint64_t s = first_seed; s < first_seed + seeds; ++s) {
        cfg.seed = s;
        const nse::testkit::DiffResult r = nse::testkit::run_differential(cfg);
        total_commands += r.stats.commands;
        total_trades += r.stats.trades;
        if (!r.ok) {
            std::printf("MISMATCH %s\n", r.message.c_str());
            std::printf("replay: %s --first-seed %llu --seeds 1 --commands %llu --invariants\n",
                        argv[0], static_cast<unsigned long long>(s),
                        static_cast<unsigned long long>(r.stats.commands));
            return 1;
        }
        std::printf("seed %llu ok: %llu commands, %llu trades, %llu rejects, %llu cancels, "
                    "%llu modifies, max book %zu\n",
                    static_cast<unsigned long long>(s),
                    static_cast<unsigned long long>(r.stats.commands),
                    static_cast<unsigned long long>(r.stats.trades),
                    static_cast<unsigned long long>(r.stats.rejects),
                    static_cast<unsigned long long>(r.stats.cancels),
                    static_cast<unsigned long long>(r.stats.modifies), r.stats.max_book_size);
        std::fflush(stdout);
    }
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("ALL OK: %llu seeds, %llu commands, %llu trades, zero differences (%.1f s)\n",
                static_cast<unsigned long long>(seeds),
                static_cast<unsigned long long>(total_commands),
                static_cast<unsigned long long>(total_trades), seconds);
    return 0;
}
