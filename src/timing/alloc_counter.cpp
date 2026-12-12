#include "timing/alloc_counter.hpp"

#include <cstdlib>
#include <new>

namespace {

bool g_counting = false;
std::size_t g_allocations = 0;

void* allocate(std::size_t n) {
    if (g_counting) {
        ++g_allocations;
    }
    if (void* p = std::malloc(n == 0 ? 1 : n)) {
        return p;
    }
    throw std::bad_alloc();
}

void* allocate_aligned(std::size_t n, std::align_val_t al) {
    if (g_counting) {
        ++g_allocations;
    }
    const auto a = static_cast<std::size_t>(al);
    const std::size_t size = (n + a - 1) / a * a; // aligned_alloc wants a multiple of the alignment
    if (void* p = std::aligned_alloc(a, size == 0 ? a : size)) {
        return p;
    }
    throw std::bad_alloc();
}

} // namespace

namespace nse::timing {

void count_allocations(bool on) noexcept { g_counting = on; }
std::size_t allocations() noexcept { return g_allocations; }

} // namespace nse::timing

// The replaceable global allocation functions ([new.delete]): every form, so nothing
// bypasses the count.
void* operator new(std::size_t n) { return allocate(n); }
void* operator new[](std::size_t n) { return allocate(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    try {
        return allocate(n);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    try {
        return allocate(n);
    } catch (...) {
        return nullptr;
    }
}
void* operator new(std::size_t n, std::align_val_t al) { return allocate_aligned(n, al); }
void* operator new[](std::size_t n, std::align_val_t al) { return allocate_aligned(n, al); }

void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
