// Data-set space with the same Flow: weigh a cloud of particles against a
// measurement in parallel, then fold the weighted particles into an estimate.
// map(f, Parallel{n}) spreads the work over the thread pool and keeps the
// input order, so the result is the same as a sequential run.
//
// Replaces the old geoParticleFilter example.
#include "weave/weave.hpp"

#include <cmath>
#include <exception>
#include <format>
#include <iostream>
#include <random>
#include <vector>

namespace {

struct Particle {
    double x = 0.0;
    double y = 0.0;
};

struct Weighted {
    Particle p;
    double weight = 0.0;
};

struct Measurement {
    double x;
    double y;
    double sigma;
};

struct Weigh {
    Measurement m;
    Weighted operator()(Particle p) const {
        const double dx = p.x - m.x;
        const double dy = p.y - m.y;
        return Weighted{p, std::exp(-(dx * dx + dy * dy) / (2.0 * m.sigma * m.sigma))};
    }
};

struct Sum {
    double weight = 0.0;
    double x = 0.0;
    double y = 0.0;
};

Sum accumulate(Sum s, Weighted w) { return Sum{s.weight + w.weight, s.x + w.weight * w.p.x, s.y + w.weight * w.p.y}; }

std::vector<Particle> spread(std::size_t n) {
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> coordinate(-50.0, 50.0);
    std::vector<Particle> cloud(n);
    for (auto &p : cloud) {
        p = Particle{coordinate(rng), coordinate(rng)};
    }
    return cloud;
}

weave::Task<int> run() {
    const Measurement gps{12.0, -7.5, 3.0};
    const auto cloud = spread(20000);

    const auto weigh = weave::Flow<Particle>::from(cloud).map(Weigh{gps}, weave::Parallel{});
    const Sum parallel = co_await weigh.fold(Sum{}, accumulate);
    const Sum sequential = co_await weave::Flow<Particle>::from(cloud).map(Weigh{gps}).fold(Sum{}, accumulate);

    const double x = parallel.x / parallel.weight;
    const double y = parallel.y / parallel.weight;
    std::cout << std::format("estimate ({:.2f}, {:.2f}) from {} particles; measurement ({:.1f}, {:.1f})\n", x, y,
                             cloud.size(), gps.x, gps.y);
    const bool same = parallel.weight == sequential.weight && parallel.x == sequential.x;
    std::cout << std::format("parallel and sequential runs {}\n", same ? "agree exactly" : "DIFFER");
    co_return (same && std::abs(x - gps.x) < 1.0 && std::abs(y - gps.y) < 1.0) ? 0 : 1;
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
