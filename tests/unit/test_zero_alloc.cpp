// D40: no heap allocation in the hot path after warm-up, enforced by a test.
// apps/replay_bench reports the same on NSE's data ("first pass / worst later
// pass"); this test keeps it true in CI, where that data is not available.

#include "matching/order_book.hpp"
#include "testkit/order_generator.hpp"
#include "timing/alloc_counter.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <vector>

using namespace nse;
using namespace nse::testkit;

namespace {

// Counts events and allocates nothing (an EventRecorder would grow a vector).
struct CountingListener final : Listener {
    std::size_t events = 0;
    std::size_t trades = 0;
    void on_accepted(OrderId) override { ++events; }
    void on_rejected(OrderId, RejectReason) override { ++events; }
    void on_trade(const Trade&) override { ++events, ++trades; }
    void on_cancelled(OrderId, Qty, CancelReason) override { ++events; }
    void on_modified(OrderId, Price, Qty, bool) override { ++events; }
};

} // namespace

TEST_CASE("zero allocations: a warmed-up book replays its workload without allocating", "[alloc]") {
    for (const std::uint64_t seed : {1ULL, 2ULL, 3ULL}) {
        CountingListener listener;
        OrderBook book(listener, 5);

        // Warm-up: generate the workload against the live book (the generator looks at
        // the book's size) and keep the commands.
        OrderGenerator generator(seed);
        std::vector<Command> commands;
        commands.reserve(30'000);
        for (int i = 0; i < 30'000; ++i) {
            commands.push_back(generator.next(book.order_count()));
            apply(book, commands.back());
        }
        const std::size_t warm_events = listener.events;
        const std::size_t warm_trades = listener.trades;

        // The same workload again, on the reset book: it must not allocate.
        book.reset();
        listener = CountingListener{};
        std::size_t allocations = 0;
        {
            const timing::AllocationScope scope;
            for (const Command& c : commands) {
                apply(book, c);
            }
            allocations = scope.count();
        }
        INFO("seed " << seed);
        CHECK(allocations == 0);
        // The replay really did the same work (so a broken replay cannot pass).
        CHECK(listener.events == warm_events);
        CHECK(listener.trades == warm_trades);
        CHECK(listener.trades > 1'000);
    }
}
