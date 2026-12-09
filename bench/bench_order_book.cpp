// Stage 1 micro-benchmarks: the "before" numbers that Stage 3 improves on.
// Run only from a release build:  ./build/release/bench/bench_order_book
//
// Each benchmark keeps a realistic book: 20 price levels per side around a mid of
// Rs 1,000.00, about 500 resting orders in total. Setup and refills happen with the
// timer paused, so only the operation itself is measured.

#include "matching/order_book.hpp"

#include <benchmark/benchmark.h>

#include <cstdint>
#include <vector>

using namespace nse;

namespace {

constexpr Price kMid = 100'000;
constexpr Price kTick = 5;
constexpr int kLevels = 20;
constexpr int kOrdersPerLevel = 12;

// Bids at kMid - 1..20 ticks, asks at kMid + 1..20 ticks. Returns the next free ID.
OrderId fill_book(OrderBook& book, OrderId next_id) {
    for (int level = 1; level <= kLevels; ++level) {
        for (int k = 0; k < kOrdersPerLevel; ++k) {
            book.add(NewOrder{next_id++, Side::Buy, OrderType::Limit, kMid - level * kTick, 100});
            book.add(NewOrder{next_id++, Side::Sell, OrderType::Limit, kMid + level * kTick, 100});
        }
    }
    return next_id;
}

// Adding a passive order that rests at an existing level (no matching).
void BM_AddPassive(benchmark::State& state) {
    NullListener listener;
    OrderBook book(listener, kTick);
    OrderId id = fill_book(book, 1);
    std::vector<OrderId> added;
    added.reserve(4096);
    int level = 1;
    for (auto _ : state) {
        book.add(NewOrder{id, Side::Buy, OrderType::Limit, kMid - level * kTick, 100});
        added.push_back(id++);
        level = level == kLevels ? 1 : level + 1;
        if (added.size() == 4096) { // keep the book from growing without bound
            state.PauseTiming();
            for (const OrderId a : added) {
                book.cancel(a);
            }
            added.clear();
            state.ResumeTiming();
        }
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_AddPassive);

// Cancelling a resting order from a random-ish position in its queue.
void BM_Cancel(benchmark::State& state) {
    NullListener listener;
    OrderBook book(listener, kTick);
    OrderId id = fill_book(book, 1);
    std::vector<OrderId> pending;
    std::size_t next = 0;
    for (auto _ : state) {
        if (next == pending.size()) {
            state.PauseTiming();
            pending.clear();
            next = 0;
            for (int i = 0; i < 4096; ++i) {
                const Price p = kMid + (1 + i % kLevels) * kTick;
                book.add(NewOrder{id, Side::Sell, OrderType::Limit, p, 100});
                pending.push_back(id++);
            }
            // Cancel in a scattered order, not queue order.
            for (std::size_t i = 0; i < pending.size(); i += 2) {
                std::swap(pending[i], pending[pending.size() - 1 - i]);
            }
            state.ResumeTiming();
        }
        book.cancel(pending[next++]);
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_Cancel);

// Reducing an order's quantity in place (keeps priority).
void BM_ModifyReduce(benchmark::State& state) {
    NullListener listener;
    OrderBook book(listener, kTick);
    const OrderId first = 1;
    const OrderId end = fill_book(book, first);
    OrderId id = first;
    Qty qty = 99;
    for (auto _ : state) {
        // Orders alternate buy/sell; even offsets from `first` are bids.
        const bool is_bid = (id - first) % 2 == 0;
        const auto level = static_cast<Price>((id - first) / 2 / kOrdersPerLevel + 1);
        const Price price = is_bid ? kMid - level * kTick : kMid + level * kTick;
        book.modify(id, price, qty);
        if (++id == end) {
            id = first;
            if (--qty == 0) {
                state.PauseTiming();
                for (OrderId o = first; o < end; ++o) { // grow back via a lost-priority modify
                    const bool bid = (o - first) % 2 == 0;
                    const auto lvl = static_cast<Price>((o - first) / 2 / kOrdersPerLevel + 1);
                    book.modify(o, bid ? kMid - lvl * kTick : kMid + lvl * kTick, 100);
                }
                qty = 99;
                state.ResumeTiming();
            }
        }
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_ModifyReduce);

// An incoming order that fully fills one resting order at the best ask.
void BM_AggressiveMatch(benchmark::State& state) {
    NullListener listener;
    OrderBook book(listener, kTick);
    OrderId id = fill_book(book, 1);
    std::int64_t left_at_best = 0;
    for (auto _ : state) {
        if (left_at_best == 0) {
            state.PauseTiming();
            for (int i = 0; i < 4096; ++i) {
                book.add(NewOrder{id++, Side::Sell, OrderType::Limit, kMid, 100});
            }
            left_at_best = 4096;
            state.ResumeTiming();
        }
        book.add(NewOrder{id++, Side::Buy, OrderType::Ioc, kMid, 100});
        --left_at_best;
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_AggressiveMatch);

// A larger incoming order that sweeps three full price levels.
void BM_SweepThreeLevels(benchmark::State& state) {
    NullListener listener;
    OrderBook book(listener, kTick);
    OrderId id = 1;
    for (auto _ : state) {
        state.PauseTiming();
        for (int level = 1; level <= 3; ++level) {
            for (int k = 0; k < 4; ++k) {
                book.add(NewOrder{id++, Side::Sell, OrderType::Limit, kMid + level * kTick, 100});
            }
        }
        state.ResumeTiming();
        book.add(NewOrder{id++, Side::Buy, OrderType::Ioc, kMid + 3 * kTick, 1200});
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_SweepThreeLevels);

} // namespace

BENCHMARK_MAIN();
