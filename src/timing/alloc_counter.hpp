#pragma once

// Counts heap allocations (calls to any form of operator new) while counting is on.
// Linking nse_timing replaces the global operator new/delete of the whole program with
// versions that call malloc/free and keep this count, so it sees allocations made inside
// the standard library too (a map node, a vector growing). Single-threaded use only.
//
// Plan section 11: allocations in the timed region must reach 0 by the end of Stage 3.

#include <cstddef>

namespace nse::timing {

void count_allocations(bool on) noexcept;
std::size_t allocations() noexcept; // since the program started, while counting was on

// Counts what happens in its scope.
class AllocationScope {
public:
    AllocationScope() noexcept : before_(allocations()) { count_allocations(true); }
    ~AllocationScope() { count_allocations(false); }
    AllocationScope(const AllocationScope&) = delete;
    AllocationScope& operator=(const AllocationScope&) = delete;
    std::size_t count() const noexcept { return allocations() - before_; }

private:
    std::size_t before_;
};

} // namespace nse::timing
