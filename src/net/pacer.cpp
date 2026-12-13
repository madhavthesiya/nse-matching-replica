#include "net/pacer.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace nse::net {

std::vector<std::int64_t> schedule(std::span<const mtbt::Nanos> times, const PaceConfig& config) {
    std::vector<std::int64_t> due(times.size(), 0);
    switch (config.mode) {
    case PaceMode::Max:
        break;
    case PaceMode::Rate:
        if (!(config.rate > 0)) {
            throw std::invalid_argument("pacer: the rate must be positive");
        }
        for (std::size_t i = 0; i < times.size(); ++i) {
            due[i] = std::llround(static_cast<double>(i) * 1e9 / config.rate);
        }
        break;
    case PaceMode::RealTime: {
        if (!(config.speed > 0) || config.max_gap < 0) {
            throw std::invalid_argument("pacer: the speed must be positive and the gap cap >= 0");
        }
        std::int64_t exchange = 0; // exchange time elapsed, with long gaps cut
        for (std::size_t i = 1; i < times.size(); ++i) {
            const std::int64_t gap = times[i] - times[i - 1];
            if (gap < 0) {
                throw std::invalid_argument("pacer: timestamps go backwards");
            }
            exchange += std::min(gap, config.max_gap);
            due[i] = std::llround(static_cast<double>(exchange) / config.speed);
        }
        break;
    }
    }
    return due;
}

} // namespace nse::net
