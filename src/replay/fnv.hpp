#pragma once

// FNV-1a, 64-bit, fed each value's 8 bytes, least significant first. The golden files
// (tests/golden/) use it, and tools/python_check computes the same hash independently.

#include <cstdint>

namespace nse::replay {

inline constexpr std::uint64_t kFnvOffset = 14'695'981'039'346'656'037ULL;

constexpr std::uint64_t fnv_mix(std::uint64_t h, std::uint64_t value) noexcept {
    for (int i = 0; i < 8; ++i) {
        h ^= (value >> (8 * i)) & 0xFF;
        h *= 1'099'511'628'211ULL; // FNV-1a 64-bit prime
    }
    return h;
}

} // namespace nse::replay
