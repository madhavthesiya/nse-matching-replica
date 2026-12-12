#include "timing/tsc.hpp"

#include <algorithm>
#include <vector>

namespace nse::timing {

Calibration calibrate(std::chrono::milliseconds window) {
    Calibration c;

    // Rate: TSC ticks over a steady_clock interval; the median of five rounds, since an
    // interruption between the paired reads can push one round either way.
    std::vector<double> rates;
    for (int round = 0; round < 5; ++round) {
        const auto w0 = std::chrono::steady_clock::now();
        const std::uint64_t t0 = start();
        auto w1 = w0;
        while (w1 - w0 < window / 5) {
            w1 = std::chrono::steady_clock::now();
        }
        const std::uint64_t t1 = stop();
        const double ns = std::chrono::duration<double, std::nano>(w1 - w0).count();
        rates.push_back(static_cast<double>(t1 - t0) / ns);
    }
    std::sort(rates.begin(), rates.end());
    c.ticks_per_ns = rates[rates.size() / 2];

    // Overhead of one start()/stop() pair with nothing between.
    std::vector<std::uint64_t> d(100'000);
    for (std::uint64_t& x : d) {
        const std::uint64_t a = start();
        const std::uint64_t b = stop();
        x = b - a;
    }
    std::sort(d.begin(), d.end());
    c.overhead_min = d.front();
    c.overhead_median = d[d.size() / 2];
    return c;
}

} // namespace nse::timing
