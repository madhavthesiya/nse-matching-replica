// FreeListPool (src/matching/pool.hpp): slots are reused, never move, and a reset
// pool reaches its old size without allocating.

#include "matching/pool.hpp"
#include "timing/alloc_counter.hpp"

#include <catch2/catch_test_macros.hpp>

#include <set>
#include <vector>

using nse::FreeListPool;

namespace {

struct Node {
    int value = 0;
    Node* next = nullptr;
};

using Pool = FreeListPool<Node>;

} // namespace

TEST_CASE("pool: slots are distinct while in use", "[pool]") {
    Pool pool;
    std::vector<Node*> nodes;
    for (int i = 0; i < 1000; ++i) {
        nodes.push_back(pool.allocate());
        nodes.back()->value = i;
    }
    CHECK(std::set<Node*>(nodes.begin(), nodes.end()).size() == 1000);
    CHECK(pool.in_use() == 1000);
    CHECK(pool.capacity() >= 1000);
    // Writing one slot never disturbed another.
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        CHECK(nodes[i]->value == static_cast<int>(i));
    }
}

TEST_CASE("pool: a released slot is the next one handed out", "[pool]") {
    Pool pool;
    Node* a = pool.allocate();
    Node* b = pool.allocate();
    Node* c = pool.allocate();
    pool.release(b);
    pool.release(a);
    CHECK(pool.in_use() == 1);
    CHECK(pool.allocate() == a); // last released, first reused
    CHECK(pool.allocate() == b);
    CHECK(pool.allocate() != c);
    CHECK(pool.in_use() == 4);
}

TEST_CASE("pool: slots never move when the pool grows", "[pool]") {
    Pool pool;
    std::vector<Node*> first;
    for (std::size_t i = 0; i < Pool::kFirstChunk; ++i) {
        first.push_back(pool.allocate());
        first.back()->value = static_cast<int>(i);
    }
    for (int i = 0; i < 10'000; ++i) {
        pool.allocate()->value = -1; // forces many new chunks
    }
    for (std::size_t i = 0; i < first.size(); ++i) {
        CHECK(first[i]->value == static_cast<int>(i));
    }
}

TEST_CASE("pool: chunks double from kFirstChunk up to kMaxChunk", "[pool]") {
    Pool pool;
    CHECK(pool.capacity() == 0);
    pool.allocate();
    CHECK(pool.capacity() == Pool::kFirstChunk);
    for (std::size_t i = 1; i <= Pool::kFirstChunk; ++i) {
        pool.allocate();
    }
    CHECK(pool.capacity() == 3 * Pool::kFirstChunk);
    while (pool.capacity() < 4 * Pool::kMaxChunk) {
        pool.allocate();
    }
    const std::size_t before = pool.capacity();
    while (pool.in_use() < before) {
        pool.allocate();
    }
    pool.allocate();
    CHECK(pool.capacity() == before + Pool::kMaxChunk);
}

TEST_CASE("pool: after reset, reaching the old size allocates nothing", "[pool]") {
    Pool pool;
    std::vector<Node*> first;
    for (int i = 0; i < 5'000; ++i) {
        first.push_back(pool.allocate());
    }
    for (int i = 0; i < 5'000; i += 3) {
        pool.release(first[static_cast<std::size_t>(i)]);
    }
    const std::size_t capacity = pool.capacity();
    pool.reset();
    CHECK(pool.in_use() == 0);

    std::size_t allocations = 0;
    {
        const nse::timing::AllocationScope scope;
        for (int i = 0; i < 5'000; ++i) {
            pool.allocate()->value = i;
        }
        allocations = scope.count();
    }
    CHECK(allocations == 0);
    CHECK(pool.capacity() == capacity);
    CHECK(pool.in_use() == 5'000);
}

#ifdef NSE_INVARIANTS
TEST_CASE("pool: a released slot is wiped, so a stale read shows", "[pool]") {
    // Only in builds with NSE_INVARIANTS. The read after release() is the point of the
    // test: the pool still owns the memory, so it is valid, and must not find the 42.
    Pool pool;
    Node* node = pool.allocate();
    node->value = 42;
    pool.release(node);
    CHECK(node->value == 0);
}
#endif
