// One pipeline, two kinds of input. `signals` is written once and run both
// over a stored price history (data-set space) and over live prices arriving
// on a topic (event time). Windows are by event time in both cases, so the
// results agree.
//
// Replaces the old financialAnalysis and functional examples.
#include "weave/weave.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <format>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace std::chrono_literals;

struct Trade {
    std::string symbol;
    double price{};
    weave::Timestamp at{};
};

struct Bar {
    weave::Timestamp start{};
    double mean{};
    double low{};
    double high{};
    std::size_t trades{};
};

Bar summarise(weave::Window<Trade> window) {
    Bar bar{window.start, 0.0, window.values.front().price, window.values.front().price, window.values.size()};
    double sum = 0.0;
    for (const Trade &t : window.values) {
        sum += t.price;
        bar.low = std::min(bar.low, t.price);
        bar.high = std::max(bar.high, t.price);
    }
    bar.mean = sum / static_cast<double>(window.values.size());
    return bar;
}

struct Momentum {
    double previous_mean = 0.0;
    double change = 0.0;
    std::size_t bars = 0;
};

Momentum next_momentum(Momentum state, const Bar &bar) {
    state.change = state.bars == 0 ? 0.0 : bar.mean - state.previous_mean;
    state.previous_mean = bar.mean;
    ++state.bars;
    return state;
}

/// The business logic, independent of where trades come from.
weave::Flow<Momentum> signals(const weave::Flow<Trade> &trades) {
    return trades.filter([](const Trade &t) { return t.symbol == "ACME"; })
        .window(1min)
        .map(summarise)
        .scan(Momentum{}, next_momentum);
}

std::vector<Trade> history() {
    const weave::Timestamp open{std::chrono::hours{24 * 365 * 50}};
    std::vector<Trade> trades;
    for (int i = 0; i < 600; ++i) {
        const double price = 100.0 + 5.0 * std::sin(i / 60.0);
        trades.emplace_back(i % 3 == 0 ? "OTHER" : "ACME", price, open + std::chrono::seconds{i});
    }
    return trades;
}

weave::Task<void> replay_live(weave::Topic<Trade> live, std::vector<Trade> trades) {
    for (Trade &t : trades) {
        const weave::Timestamp at = t.at;
        (void)co_await live.publish(std::move(t), at);
    }
    live.close();
}

weave::Task<std::vector<Momentum>> run_live(std::vector<Trade> trades) {
    weave::Topic<Trade> live;
    // Subscribe and start consuming before anything is published.
    auto results = weave::start(signals(live.subscribe()).collect());
    co_await replay_live(std::move(live), std::move(trades));
    co_return co_await std::move(results);
}

weave::Task<int> run() {
    const auto trades = history();
    const auto stored =
        co_await signals(weave::Flow<Trade>::from(trades, [](const Trade &t) { return t.at; })).collect();
    const auto live = co_await run_live(trades);

    for (const Momentum &m : stored) {
        std::cout << std::format("bar {:2}: mean {:.3f}, change {:+.3f}\n", m.bars, m.previous_mean, m.change);
    }
    const bool same = stored.size() == live.size() &&
                      std::equal(stored.begin(), stored.end(), live.begin(), [](const Momentum &a, const Momentum &b) {
                          return a.bars == b.bars && a.previous_mean == b.previous_mean && a.change == b.change;
                      });
    std::cout << std::format("{} one-minute bars; stored and live runs {}\n", stored.size(), same ? "agree" : "DIFFER");
    co_return (same && stored.size() == 10) ? 0 : 1;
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
