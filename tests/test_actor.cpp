#include "weave/actor.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace std::chrono_literals;
using weave::Address;
using weave::Event;
using weave::Task;

namespace {

struct Counter {
    int total = 0;
};

int add(Counter &state, int amount) {
    state.total += amount;
    return state.total;
}

Task<int> add_slowly(Counter &state, int amount) {
    co_await weave::sleep_for(100us);
    state.total += amount;
    co_return state.total;
}

Task<int> hammer(Address<int, int> counter, int times) {
    for (int i = 0; i < times; ++i) {
        (void)co_await counter.send(1);
    }
    co_return co_await counter.call(0);
}

} // namespace

TEST_CASE("an actor answers requests and owns its state") {
    weave::Runtime rt({.threads = 4});
    auto counter = weave::spawn<int>(rt, Counter{}, add);
    REQUIRE(rt.block_on(counter.call(5)) == 5);
    REQUIRE(rt.block_on(counter.call(2)) == 7);
}

TEST_CASE("concurrent senders never race on actor state") {
    weave::Runtime rt({.threads = 4});
    auto counter = weave::spawn<int>(rt, Counter{}, add_slowly, {.mailbox = 4});
    std::vector<Task<int>> senders;
    senders.reserve(8);
    for (int i = 0; i < 8; ++i) {
        senders.push_back(hammer(counter, 50));
    }
    (void)rt.block_on(weave::when_all(std::move(senders)));
    REQUIRE(rt.block_on(counter.call(0)) == 400);
}

TEST_CASE("handler exceptions are rethrown to the caller and the actor keeps running") {
    weave::Runtime rt({.threads = 2});
    auto picky = weave::spawn<int>(rt, 0, [](int &calls, int x) {
        ++calls;
        if (x < 0) {
            throw std::invalid_argument("negative");
        }
        return calls;
    });
    REQUIRE_THROWS_AS(rt.block_on(picky.call(-1)), std::invalid_argument);
    REQUIRE(rt.block_on(picky.call(1)) == 2);
}

TEST_CASE("a stopped actor refuses new work") {
    weave::Runtime rt({.threads = 2});
    auto echo = weave::spawn<std::string>(rt, 0, [](int &, std::string s) { return s; });
    echo.stop();
    REQUIRE_THROWS_AS(rt.block_on(echo.call("hi")), weave::Stopped);
    REQUIRE_FALSE(echo.try_send("hi"));
}

TEST_CASE("an actor's state is destroyed once its last address is gone") {
    auto alive = std::make_shared<int>(1);
    std::weak_ptr<int> watch = alive;
    {
        weave::Runtime rt({.threads = 2});
        {
            auto holder =
                weave::spawn<int>(rt, std::move(alive), [](const std::shared_ptr<int> &state, int x) { *state += x; });
            REQUIRE(holder.try_send(1));
        }
        rt.wait_idle();
        REQUIRE(watch.expired());
    }
}

TEST_CASE("handlers can see event time") {
    weave::Runtime rt({.threads = 1});
    auto stamp = weave::spawn<int>(rt, 0, [](int &, Event<int> e) { return e.time; });
    const auto at = weave::Timestamp{std::chrono::seconds{3}};
    auto body = [](Address<int, weave::Timestamp> a, weave::Timestamp t) -> Task<weave::Timestamp> {
        (void)co_await a.send(1, t);
        co_return co_await a.call(2);
    };
    REQUIRE(rt.block_on(body(stamp, at)) >= at);
}

TEST_CASE("a flow can feed an actor") {
    weave::Runtime rt({.threads = 2});
    auto sum = weave::spawn<int>(rt, Counter{}, add);
    rt.block_on(weave::Flow<int>::from({1, 2, 3}).to(sum));
    REQUIRE(rt.block_on(sum.call(0)) == 6);
}
