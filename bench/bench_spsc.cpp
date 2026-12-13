// SPSC ring micro-benchmarks (Stage 4.7): what the cache-line layout and the cached indices
// in net/spsc_ring.hpp are worth, measured rather than assumed.
//
//   throughput: one thread pushes 2^20 integers, another pops them.
//   round trip: one value goes there and back through two rings (one-way ~ half of it).
//
// Layouts: kAlign 8 puts both indices on one cache line (false sharing); 64 gives each
// side its own line; 128 also keeps them off adjacent lines (Intel's spatial prefetcher
// fetches lines in pairs). "uncached" reads the other side's index on every operation.
//
// Threads float unless NSE_BENCH_CPUS="P,C" pins producer and consumer (e.g. "2,4"). Run
// only from a release build; numbers from a shared machine are a smoke test.

#include "net/spsc_ring.hpp"

#include <benchmark/benchmark.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <thread>

using nse::net::SpscRing;

namespace {

int bench_cpu(int which) { // which: 0 producer, 1 consumer; -1 if not pinned
    const char* env = std::getenv("NSE_BENCH_CPUS");
    if (env == nullptr) {
        return -1;
    }
    const std::string s(env);
    const auto comma = s.find(',');
    if (comma == std::string::npos) {
        return -1;
    }
    return std::stoi(which == 0 ? s.substr(0, comma) : s.substr(comma + 1));
}

void pin_self(int cpu) {
    if (cpu < 0) {
        return;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(static_cast<std::size_t>(cpu), &set);
    pthread_setaffinity_np(pthread_self(), sizeof set, &set);
}

template <std::size_t kAlign, bool kCached>
void throughput(benchmark::State& state) {
    constexpr std::uint64_t kItems = 1 << 20;
    pin_self(bench_cpu(0));
    for (auto _ : state) {
        SpscRing<std::uint64_t, kAlign, kCached> ring(1024);
        std::uint64_t sum = 0;
        std::thread consumer([&] {
            pin_self(bench_cpu(1));
            for (std::uint64_t got = 0; got < kItems;) {
                if (const std::uint64_t* v = ring.front()) {
                    sum += *v;
                    ring.pop();
                    ++got;
                }
            }
        });
        for (std::uint64_t i = 0; i < kItems; ++i) {
            while (!ring.try_push(i)) {
            }
        }
        consumer.join();
        if (sum != kItems * (kItems - 1) / 2) {
            state.SkipWithError("lost or duplicated items");
        }
    }
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations() * kItems));
}

template <std::size_t kAlign, bool kCached>
void round_trip(benchmark::State& state) {
    pin_self(bench_cpu(0));
    SpscRing<std::uint64_t, kAlign, kCached> there(64);
    SpscRing<std::uint64_t, kAlign, kCached> back(64);
    std::atomic<bool> done{false};
    std::thread echo([&] {
        pin_self(bench_cpu(1));
        while (!done.load(std::memory_order_relaxed)) {
            if (const std::uint64_t* v = there.front()) {
                const std::uint64_t x = *v;
                there.pop();
                while (!back.try_push(x)) {
                }
            }
        }
    });
    std::uint64_t i = 0;
    for (auto _ : state) {
        while (!there.try_push(i)) {
        }
        const std::uint64_t* r = nullptr;
        while ((r = back.front()) == nullptr) {
        }
        std::uint64_t got = *r;
        benchmark::DoNotOptimize(got);
        back.pop();
        ++i;
    }
    done.store(true, std::memory_order_relaxed);
    echo.join();
}

} // namespace

BENCHMARK(throughput<8, false>)->Name("throughput/one-line/uncached")->UseRealTime()->Unit(benchmark::kMillisecond);
BENCHMARK(throughput<8, true>)->Name("throughput/one-line/cached")->UseRealTime()->Unit(benchmark::kMillisecond);
BENCHMARK(throughput<64, false>)->Name("throughput/64B/uncached")->UseRealTime()->Unit(benchmark::kMillisecond);
BENCHMARK(throughput<64, true>)->Name("throughput/64B/cached")->UseRealTime()->Unit(benchmark::kMillisecond);
BENCHMARK(throughput<128, true>)->Name("throughput/128B/cached")->UseRealTime()->Unit(benchmark::kMillisecond);
BENCHMARK(round_trip<8, false>)->Name("round_trip/one-line/uncached")->UseRealTime();
BENCHMARK(round_trip<64, true>)->Name("round_trip/64B/cached")->UseRealTime();
BENCHMARK(round_trip<128, true>)->Name("round_trip/128B/cached")->UseRealTime();

BENCHMARK_MAIN();
