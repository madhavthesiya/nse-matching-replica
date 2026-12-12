#include "net/faults.hpp"

#include <stdexcept>

namespace nse::net {

const char* to_string(Fault fault) noexcept {
    switch (fault) {
    case Fault::None:
        return "none";
    case Fault::Drop:
        return "drop";
    case Fault::BurstDrop:
        return "burst";
    case Fault::Duplicate:
        return "duplicate";
    case Fault::Reorder:
        return "reorder";
    }
    return "?";
}

FaultInjector::FaultInjector(const FaultConfig& config) : config_(config), state_(config.seed) {
    const auto probability = [](double p) { return p >= 0 && p <= 1; };
    if (!probability(config.drop) || !probability(config.burst_start) || !probability(config.duplicate) ||
        !probability(config.reorder)) {
        throw std::invalid_argument("faults: probabilities must be in [0, 1]");
    }
    if (config.burst_start > 0 && config.burst_length < 1) {
        throw std::invalid_argument("faults: a burst needs a length of at least 1");
    }
    if (config.reorder > 0 && config.reorder_depth < 1) {
        throw std::invalid_argument("faults: reordering needs a depth of at least 1");
    }
}

double FaultInjector::uniform() noexcept {
    // splitmix64, then the top 53 bits as a double in [0, 1).
    std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z ^= z >> 31;
    return static_cast<double>(z >> 11) * 0x1.0p-53;
}

Fault FaultInjector::next() noexcept {
    if (burst_left_ > 0) {
        --burst_left_;
        return Fault::BurstDrop;
    }
    // Outside a burst, one draw per kind for every packet, so changing one rate does not shift
    // the others' choices (a burst skips the draws for the packets it drops).
    const double drop = uniform();
    const double burst = uniform();
    const double duplicate = uniform();
    const double reorder = uniform();
    if (burst < config_.burst_start) {
        burst_left_ = config_.burst_length - 1;
        return Fault::BurstDrop;
    }
    if (drop < config_.drop) {
        return Fault::Drop;
    }
    if (duplicate < config_.duplicate) {
        return Fault::Duplicate;
    }
    if (reorder < config_.reorder) {
        return Fault::Reorder;
    }
    return Fault::None;
}

} // namespace nse::net
