// The main correctness evidence: the fast OrderBook and the slow ReferenceBook must
// agree on every event and every book state for long random command sequences.
// CI runs a modest number of commands; apps/diff_fuzz runs tens of millions.

#include "testkit/differential.hpp"
#include "testkit/order_generator.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <cstdint>

using namespace nse;
using namespace nse::testkit;
using Catch::Generators::range;

TEST_CASE("generator: the same seed gives the same commands", "[generator]") {
    OrderGenerator a(42);
    OrderGenerator b(42);
    OrderGenerator c(43);
    bool any_difference_from_other_seed = false;
    for (int i = 0; i < 1000; ++i) {
        const Command x = a.next(100);
        const Command y = b.next(100);
        const Command z = c.next(100);
        REQUIRE(to_string(x) == to_string(y));
        any_difference_from_other_seed |= to_string(x) != to_string(z);
    }
    CHECK(any_difference_from_other_seed);
}

TEST_CASE("generator: the RNG is fully specified", "[generator]") {
    // splitmix64's first output for seed 0 is a published constant. If this fails,
    // stored seeds no longer reproduce old failures.
    Rng rng(0);
    CHECK(rng.next() == 0xE220A8397B1DCDAFULL);
}

TEST_CASE("differential: OrderBook matches ReferenceBook on random commands", "[differential]") {
    const auto seed = GENERATE(range<std::uint64_t>(1, 6));
    DiffConfig cfg;
    cfg.seed = seed;
    cfg.commands = 40'000;
    cfg.check_invariants = true;

    const DiffResult r = run_differential(cfg);
    INFO(r.message);
    REQUIRE(r.ok);

    // Guard against a generator that silently stopped exercising the engine.
    CHECK(r.stats.trades > 1'000);
    CHECK(r.stats.rejects > 100);
    CHECK(r.stats.modifies > 1'000);
    CHECK(r.stats.cancels > 1'000);
    CHECK(r.stats.max_book_size > 50);
}

TEST_CASE("differential: multi-leg orders across several books", "[differential][multileg]") {
    // Small books and many aggressive legs, so all three outcomes are common: every
    // unit trades, some do, none do (docs/rules/multi-leg-orders.md).
    const auto seed = GENERATE(range<std::uint64_t>(200, 204));
    DiffConfig cfg;
    cfg.seed = seed;
    cfg.commands = 20'000;
    cfg.full_book_every = 50;
    cfg.check_invariants = true;
    cfg.books = 4;
    cfg.multi_leg_pct = 10;
    cfg.generator.crossing_pct = 70;
    cfg.generator.target_book_size = 30;

    const DiffResult r = run_differential(cfg);
    INFO(r.message);
    REQUIRE(r.ok);
    // Seeds 200-203 give 1,922-2,043 orders: 140-175 trade every unit, 41-59 some.
    CHECK(r.stats.multi_leg_orders > 1'500);
    CHECK(r.stats.multi_leg_full > 100);
    CHECK(r.stats.multi_leg_partial > 25);
    CHECK(r.stats.multi_leg_orders - r.stats.multi_leg_full - r.stats.multi_leg_partial > 100);
    CHECK(r.stats.trades > 1'000);
}

TEST_CASE("differential: a small book with heavy crossing", "[differential]") {
    // Few resting orders and many aggressive ones: lots of multi-level sweeps
    // and levels emptying, which is where linked-list bugs hide.
    const auto seed = GENERATE(range<std::uint64_t>(100, 104));
    DiffConfig cfg;
    cfg.seed = seed;
    cfg.commands = 20'000;
    cfg.full_book_every = 1;
    cfg.check_invariants = true;
    cfg.generator.crossing_pct = 60;
    cfg.generator.target_book_size = 20;
    cfg.generator.market_weight = 10;

    const DiffResult r = run_differential(cfg);
    INFO(r.message);
    REQUIRE(r.ok);
    CHECK(r.stats.trades > 1'000);
}
