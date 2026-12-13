#include "weave/runtime.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using weave::Task;

namespace {

Task<int> forty_two() { co_return 42; }

Task<int> add_one(Task<int> inner) { co_return co_await std::move(inner) + 1; }

Task<std::string> fails() {
    throw std::runtime_error("boom");
    co_return std::string{};
}

Task<int> square_later(int x) {
    co_await weave::sleep_for(1ms);
    co_return x *x;
}

Task<int> deep(int n) {
    if (n == 0) {
        co_return 0;
    }
    co_return co_await deep(n - 1) + 1;
}

Task<long> many_sequential(int n) {
    long total = 0;
    for (int i = 0; i < n; ++i) {
        total += co_await forty_two();
    }
    co_return total;
}

} // namespace

TEST_CASE("block_on returns a task's value") {
    weave::Runtime rt({.threads = 2});
    REQUIRE(rt.block_on(forty_two()) == 42);
    REQUIRE(rt.block_on(add_one(forty_two())) == 43);
}

TEST_CASE("exceptions travel to the awaiter") {
    weave::Runtime rt({.threads = 2});
    REQUIRE_THROWS_WITH(rt.block_on(fails()), "boom");
}

TEST_CASE("awaiting many tasks that finish at once does not grow the stack") {
    weave::Runtime rt({.threads = 1});
    REQUIRE(rt.block_on(many_sequential(1000000)) == 42000000L);
}

TEST_CASE("recursive tasks") {
    weave::Runtime rt({.threads = 1});
    REQUIRE(rt.block_on(deep(1000)) == 1000);
}

TEST_CASE("when_all keeps the input order") {
    weave::Runtime rt({.threads = 4});
    std::vector<Task<int>> tasks;
    tasks.reserve(20);
    for (int i = 0; i < 20; ++i) {
        tasks.push_back(square_later(i));
    }
    const auto results = rt.block_on(weave::when_all(std::move(tasks)));
    REQUIRE(results.size() == 20);
    for (int i = 0; i < 20; ++i) {
        REQUIRE(results[static_cast<std::size_t>(i)] == i * i);
    }
}

TEST_CASE("offload runs blocking work off the strand") {
    weave::Runtime rt({.threads = 2});
    auto body = []() -> Task<std::thread::id> {
        co_return co_await weave::offload([] { return std::this_thread::get_id(); });
    };
    REQUIRE(rt.block_on(body()) != std::this_thread::get_id());
}

TEST_CASE("spawned tasks finish before the runtime is destroyed") {
    auto done = std::make_shared<std::atomic<int>>(0);
    {
        weave::Runtime rt({.threads = 2});
        auto work = [](std::shared_ptr<std::atomic<int>> counter) -> Task<void> {
            co_await weave::sleep_for(2ms);
            counter->fetch_add(1);
        };
        for (int i = 0; i < 10; ++i) {
            rt.spawn(work(done));
        }
    }
    REQUIRE(done->load() == 10);
}

TEST_CASE("errors from spawned tasks reach on_error") {
    std::atomic<int> errors{0};
    {
        weave::Runtime rt({.threads = 1, .on_error = [&errors](const std::exception_ptr &) { errors.fetch_add(1); }});
        rt.spawn([]() -> Task<void> {
            throw std::runtime_error("lost");
            co_return;
        }());
    }
    REQUIRE(errors.load() == 1);
}

TEST_CASE("awaiting outside a runtime is reported clearly") {
    weave::Runtime rt({.threads = 1});
    auto nested = [](const weave::Runtime *runtime) -> Task<int> { co_return runtime->block_on(forty_two()); };
    REQUIRE_THROWS_AS(rt.block_on(nested(&rt)), std::logic_error);
}

TEST_CASE("start runs a task in the background until it is awaited") {
    weave::Runtime rt({.threads = 2});
    auto body = []() -> Task<int> {
        auto later = weave::start(square_later(6));
        auto nothing = weave::start([]() -> Task<void> { co_await weave::sleep_for(1ms); }());
        co_await std::move(nothing);
        co_return co_await std::move(later);
    };
    REQUIRE(rt.block_on(body()) == 36);
    auto failing = []() -> Task<std::string> { co_return co_await weave::start(fails()); };
    REQUIRE_THROWS_WITH(rt.block_on(failing()), "boom");
}
