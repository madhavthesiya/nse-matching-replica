#pragma once

// Differential tester: feeds the same random command sequence to the fast OrderBook
// and the slow ReferenceBook and stops at the first difference in
//   - the events of each command (compared exactly, in order),
//   - the best bid and best ask after each command,
//   - the full book contents every `full_book_every` commands,
//   - and, optionally, OrderBook's structural invariants after each command.
// On a mismatch the message names the seed and the command number, so the failure
// can be replayed exactly.
//
// Multi-leg orders (matching/multi_leg.hpp) span several books, so with books > 1 each
// side runs that many books (one generator each) and multi_leg_pct of the commands are
// 2-leg or 3-leg orders across distinct books, executed with execute_multi_leg. The
// events of all books go to one recorder per side, so the order of the legs is compared
// too. books = 1 and multi_leg_pct = 0 give exactly the single-book run of before.

#include "testkit/order_generator.hpp"

#include <cstdint>
#include <string>

namespace nse::testkit {

struct DiffConfig {
    std::uint64_t seed = 1;
    std::uint64_t commands = 100'000;
    std::uint64_t full_book_every = 1'000;
    bool check_invariants = false; // O(book size) per command
    GeneratorConfig generator;
    std::uint32_t books = 1;         // 1..8
    std::uint32_t multi_leg_pct = 0; // needs books >= 3 (3-leg orders)
};

struct DiffStats {
    std::uint64_t commands = 0;
    std::uint64_t trades = 0;
    std::uint64_t rejects = 0;
    std::uint64_t cancels = 0;     // any reason
    std::uint64_t modifies = 0;    // accepted modifies
    std::size_t max_book_size = 0; // largest single book
    std::uint64_t multi_leg_orders = 0;
    std::uint64_t multi_leg_full = 0;    // every unit traded
    std::uint64_t multi_leg_partial = 0; // some units, not all
};

struct DiffResult {
    bool ok = true;
    std::string message; // empty when ok
    DiffStats stats;
};

DiffResult run_differential(const DiffConfig& config);

} // namespace nse::testkit
