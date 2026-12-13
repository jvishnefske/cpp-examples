// Bounded queues everywhere: a fast producer can never run a slow consumer
// out of memory. `publish` waits for room; `try_publish` drops instead and
// tells you so.
//
// Replaces the old circularqueue, ringBuffer and queue examples.
#include "weave/weave.hpp"

#include <chrono>
#include <exception>
#include <format>
#include <iostream>

namespace {

using namespace std::chrono_literals;

weave::Task<std::size_t> slow_consumer(weave::Flow<int> values) {
    co_return co_await values.fold(std::size_t{0}, [](std::size_t n, int) -> weave::Task<std::size_t> {
        co_await weave::sleep_for(200us);
        co_return n + 1;
    });
}

weave::Task<int> run() {
    // Waiting producer: every value arrives, the producer slows to match.
    weave::Topic<int> waiting(4);
    auto received = weave::start(slow_consumer(waiting.subscribe()));
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 200; ++i) {
        (void)co_await waiting.publish(i);
    }
    waiting.close();
    const std::size_t all = co_await std::move(received);
    const auto took = std::chrono::steady_clock::now() - started;

    // Dropping producer: never waits, counts what the consumer missed.
    weave::Topic<int> dropping(4);
    auto sampled = weave::start(slow_consumer(dropping.subscribe()));
    std::size_t dropped = 0;
    for (int i = 0; i < 200; ++i) {
        if (dropping.try_publish(i) == 0) {
            ++dropped;
        }
    }
    dropping.close();
    const std::size_t kept = co_await std::move(sampled);

    std::cout << std::format("publish:     {} of 200 delivered, producer took {} ms\n", all,
                             std::chrono::duration_cast<std::chrono::milliseconds>(took).count());
    std::cout << std::format("try_publish: {} delivered, {} dropped\n", kept, dropped);
    co_return (all == 200 && kept + dropped == 200 && dropped > 0) ? 0 : 1;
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
