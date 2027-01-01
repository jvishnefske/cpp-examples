#include "weave/topic.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using weave::Flow;
using weave::Task;
using weave::Topic;

namespace {

Task<std::vector<std::string>> publish_all(Topic<std::string> topic, std::vector<std::string> values) {
    for (auto &value : values) {
        (void)co_await topic.publish(std::move(value));
    }
    topic.close();
    co_return std::vector<std::string>{};
}

Task<std::vector<std::vector<std::string>>> fan_out(Topic<std::string> topic, Flow<std::string> a,
                                                    Flow<std::string> b) {
    std::vector<Task<std::vector<std::string>>> run;
    run.push_back(a.collect());
    run.push_back(b.map([](const std::string &s) { return s + "!"; }).collect());
    run.push_back(publish_all(std::move(topic), {"x", "y", "z"}));
    co_return co_await weave::when_all(std::move(run));
}

} // namespace

TEST_CASE("every subscriber sees every value published after it subscribed") {
    weave::Runtime rt({.threads = 3});
    Topic<std::string> topic(1);
    auto a = topic.subscribe();
    auto b = topic.subscribe();
    REQUIRE(topic.subscribers() == 2);
    const auto results = rt.block_on(fan_out(std::move(topic), std::move(a), std::move(b)));
    REQUIRE(results[0] == std::vector<std::string>{"x", "y", "z"});
    REQUIRE(results[1] == std::vector<std::string>{"x!", "y!", "z!"});
}

TEST_CASE("try_publish skips full subscribers instead of waiting") {
    Topic<int> topic(1);
    auto subscription = topic.subscribe();
    REQUIRE(topic.try_publish(1) == 1);
    REQUIRE(topic.try_publish(2) == 0);
}

TEST_CASE("subscribing to a closed topic gives an empty stream") {
    weave::Runtime rt({.threads = 1});
    Topic<int> topic;
    topic.close();
    REQUIRE(rt.block_on(topic.subscribe().collect()).empty());
}

TEST_CASE("dropping a subscription unregisters it") {
    Topic<int> topic;
    {
        auto subscription = topic.subscribe();
        REQUIRE(topic.subscribers() == 1);
    }
    REQUIRE(topic.try_publish(1) == 0);
    REQUIRE(topic.subscribers() == 0);
}
