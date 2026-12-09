#pragma once

// Differential tester: feeds the same random command sequence to the fast OrderBook
// and the slow ReferenceBook and stops at the first difference in
//   - the events of each command (compared exactly, in order),
//   - the best bid and best ask after each command,
//   - the full book contents every `full_book_every` commands,
//   - and, optionally, OrderBook's structural invariants after each command.
// On a mismatch the message names the seed and the command number, so the failure
// can be replayed exactly.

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
};

struct DiffStats {
    std::uint64_t commands = 0;
    std::uint64_t trades = 0;
    std::uint64_t rejects = 0;
    std::uint64_t cancels = 0;     // any reason
    std::uint64_t modifies = 0;    // accepted modifies
    std::size_t max_book_size = 0;
};

struct DiffResult {
    bool ok = true;
    std::string message; // empty when ok
    DiffStats stats;
};

DiffResult run_differential(const DiffConfig& config);

} // namespace nse::testkit
