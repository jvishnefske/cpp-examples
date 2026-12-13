// A one-dimensional Kalman filter is a fold over time: the estimate is state
// carried from one reading to the next. `scan` carries it by value, so the
// filter is a plain function with no shared mutable state.
//
// Replaces the old kalmanFilter example.
#include "weave/weave.hpp"

#include <chrono>
#include <cmath>
#include <exception>
#include <format>
#include <iostream>
#include <vector>

namespace {

using namespace std::chrono_literals;

struct Estimate {
    double value = 0.0;
    double variance = 1000.0; // start knowing nothing
};

struct Kalman {
    double process_noise;
    double sensor_noise;

    Estimate operator()(Estimate e, double reading) const {
        const double predicted_variance = e.variance + process_noise;
        const double gain = predicted_variance / (predicted_variance + sensor_noise);
        return Estimate{e.value + gain * (reading - e.value), (1.0 - gain) * predicted_variance};
    }
};

/// Readings of `truth` with a sensor wobble of about +-2 made of two
/// unrelated sine waves. It averages out like noise but is the same on every
/// run, so the example's output is reproducible.
std::vector<double> noisy_readings(double truth, std::size_t n) {
    std::vector<double> readings;
    readings.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto t = static_cast<double>(i);
        readings.push_back(truth + 1.5 * std::sin(1.7 * t) + 1.3 * std::sin(0.37 * t + 1.0));
    }
    return readings;
}

weave::Task<int> run() {
    constexpr double truth = 21.0;
    const auto readings = noisy_readings(truth, 500);
    const Kalman filter{0.001, 4.0};

    const auto estimates = co_await weave::Flow<double>::from(readings).scan(Estimate{}, filter).collect();

    // The same filter, summarised per block of 100 readings.
    const auto block_means = co_await weave::Flow<double>::from(readings)
                                 .scan(Estimate{}, filter)
                                 .window(weave::elements(100))
                                 .map([](weave::Window<Estimate> w) { return w.values.back().value; })
                                 .collect();

    for (std::size_t i = 0; i < block_means.size(); ++i) {
        std::cout << std::format("after {:3} readings: {:.3f}\n", (i + 1) * 100, block_means[i]);
    }
    const double final_error = std::abs(estimates.back().value - truth);
    std::cout << std::format("final estimate {:.3f} (truth {:.1f}, error {:.3f})\n", estimates.back().value, truth,
                             final_error);
    co_return (final_error < 0.5 && block_means.size() == 5) ? 0 : 1;
}

} // namespace

namespace {

int program() {
    weave::Runtime runtime;
    return runtime.block_on(run());
}

} // namespace

int main() {
    try {
        return program();
    } catch (const std::exception &e) {
        std::cerr << "error: " << e.what() << '\n';
    } catch (...) {
        std::cerr << "error: unknown exception\n";
    }
    return 1;
}
