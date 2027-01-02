#include "weave/flow.hpp"
#include "weave/topic.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include "test_error.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

using namespace std::chrono_literals;
using weave::Flow;
using weave::Task;
using weave::Timestamp;
using weave::Window;

namespace {

Timestamp at(int ms) { return Timestamp{std::chrono::milliseconds{ms}}; }

Task<int> twice_later(int x) {
    co_await weave::sleep_for(std::chrono::microseconds{(x % 3) * 100});
    co_return 2 * x;
}

} // namespace

TEST_CASE("map, filter and collect over a dataset") {
    weave::Runtime rt({.threads = 2});
    const auto evens =
        Flow<int>::from({1, 2, 3, 4, 5, 6}).filter([](const int &x) { return x % 2 == 0; }).map([](int x) {
            return std::to_string(x);
        });
    REQUIRE(rt.block_on(evens.collect()) == std::vector<std::string>{"2", "4", "6"});
    // A Flow is a description: running it again gives the same result.
    REQUIRE(rt.block_on(evens.collect()) == std::vector<std::string>{"2", "4", "6"});
}

TEST_CASE("map accepts coroutine stages") {
    weave::Runtime rt({.threads = 2});
    const auto doubled = Flow<int>::from({1, 2, 3}).map(twice_later);
    REQUIRE(rt.block_on(doubled.collect()) == std::vector<int>{2, 4, 6});
}

TEST_CASE("parallel map keeps the input order") {
    weave::Runtime rt({.threads = 4});
    std::vector<int> input(200);
    for (int i = 0; i < 200; ++i) {
        input[static_cast<std::size_t>(i)] = i;
    }
    const auto out = rt.block_on(Flow<int>::from(input).map(twice_later, weave::Parallel{8}).collect());
    REQUIRE(out.size() == 200);
    for (int i = 0; i < 200; ++i) {
        REQUIRE(out[static_cast<std::size_t>(i)] == 2 * i);
    }
}

TEST_CASE("scan and fold carry state by value") {
    weave::Runtime rt({.threads = 1});
    const auto running = Flow<int>::from({1, 2, 3, 4}).scan(0, [](int sum, int x) { return sum + x; });
    REQUIRE(rt.block_on(running.collect()) == std::vector<int>{1, 3, 6, 10});
    REQUIRE(rt.block_on(Flow<int>::from({1, 2, 3, 4}).fold(0, [](int a, int x) { return a + x; })) == 10);
}

TEST_CASE("windows over positions and over event time agree") {
    weave::Runtime rt({.threads = 1});
    const auto by_position = Flow<int>::from({1, 2, 3, 4, 5}).window(weave::elements(2));
    const auto windows = rt.block_on(by_position.collect());
    REQUIRE(windows.size() == 3);
    REQUIRE(windows[0].values == std::vector<int>{1, 2});
    REQUIRE(windows[1].values == std::vector<int>{3, 4});
    REQUIRE(windows[2].values == std::vector<int>{5});

    const auto by_time = Flow<int>::from_events({{at(0), 1}, {at(4), 2}, {at(11), 3}, {at(12), 4}, {at(25), 5}})
                             .window(10ms)
                             .map([](const Window<int> &w) { return w.values.size(); });
    REQUIRE(rt.block_on(by_time.collect()) == std::vector<std::size_t>{2, 2, 1});
}

TEST_CASE("events arriving after their window closed are counted as late") {
    weave::Runtime rt({.threads = 1});
    weave::Topic<int> topic;
    const auto stream = topic.subscribe().window(10ms);
    auto body = [](weave::Topic<int> t, Flow<Window<int>> windows) -> Task<std::vector<Window<int>>> {
        std::vector<Task<std::vector<Window<int>>>> run;
        run.push_back(windows.collect());
        auto feed = [](weave::Topic<int> topic_handle) -> Task<std::vector<Window<int>>> {
            (void)co_await topic_handle.publish(1, at(1));
            (void)co_await topic_handle.publish(2, at(15)); // closes [0,10)
            (void)co_await topic_handle.publish(3, at(5));  // late
            (void)co_await topic_handle.publish(4, at(16));
            topic_handle.close();
            co_return std::vector<Window<int>>{};
        };
        run.push_back(feed(std::move(t)));
        auto results = co_await weave::when_all(std::move(run));
        co_return std::move(results[0]);
    };
    const auto windows = rt.block_on(body(std::move(topic), stream));
    REQUIRE(windows.size() == 2);
    REQUIRE(windows[0].values == std::vector<int>{1});
    REQUIRE(windows[1].values == std::vector<int>{2, 4});
    REQUIRE(windows[1].late == 1);
}

TEST_CASE("generate pulls a live source until it ends") {
    weave::Runtime rt({.threads = 1});
    auto counter = std::make_shared<int>(0);
    const auto live = Flow<int>::generate([counter]() -> std::optional<int> {
        if (*counter == 3) {
            return std::nullopt;
        }
        return (*counter)++;
    });
    const auto events = rt.block_on(live.collect_events());
    REQUIRE(events.size() == 3);
    REQUIRE(events[0].value == 0);
    REQUIRE(events[2].time >= events[0].time);
}

TEST_CASE("exceptions in a stage end the run and reach the caller") {
    weave::Runtime rt({.threads = 1});
    const auto broken = Flow<int>::from({1, 2, 3}).map([](int x) {
        if (x == 2) {
            throw weave_test::TestError("bad element");
        }
        return x;
    });
    REQUIRE_THROWS_WITH(rt.block_on(broken.collect()), "bad element");
}
