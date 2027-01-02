#include "weave/channel.hpp"
#include "weave/runtime.hpp"

#include <catch2/catch_test_macros.hpp>

#include "test_error.hpp"

#include <optional>
#include <vector>

using weave::Channel;
using weave::Task;

namespace {

Task<void> produce(Channel<int> channel, int count) {
    for (int i = 0; i < count; ++i) {
        if (!co_await channel.send(i)) {
            throw weave_test::TestError("channel closed early");
        }
    }
    channel.close();
}

Task<std::vector<int>> consume(Channel<int> channel) {
    std::vector<int> seen;
    while (std::optional<int> value = co_await channel.receive()) {
        seen.push_back(*value);
    }
    co_return seen;
}

Task<std::vector<int>> produce_then_nothing(Channel<int> channel, int count) {
    co_await produce(std::move(channel), count);
    co_return std::vector<int>{};
}

/// Producer and consumer run concurrently on their own strands.
Task<std::vector<int>> pipe(Channel<int> channel, int count) {
    std::vector<Task<std::vector<int>>> both;
    both.push_back(produce_then_nothing(channel, count));
    both.push_back(consume(channel));
    auto results = co_await weave::when_all(std::move(both));
    co_return std::move(results[1]);
}

} // namespace

TEST_CASE("a bounded channel delivers in order and applies back-pressure") {
    weave::Runtime rt({.threads = 4});
    Channel<int> channel(2);
    const auto seen = rt.block_on(pipe(channel, 1000));
    REQUIRE(seen.size() == 1000);
    for (int i = 0; i < 1000; ++i) {
        REQUIRE(seen[static_cast<std::size_t>(i)] == i);
    }
}

TEST_CASE("try_send respects capacity and close") {
    Channel<int> channel(1);
    REQUIRE(channel.try_send(1));
    REQUIRE_FALSE(channel.try_send(2));
    REQUIRE(channel.size() == 1);
    channel.close();
    REQUIRE(channel.closed());
    REQUIRE_FALSE(channel.try_send(3));
}

TEST_CASE("a closed channel drains, then ends") {
    weave::Runtime rt({.threads = 1});
    Channel<int> channel(4);
    REQUIRE(channel.try_send(7));
    channel.close();
    const auto seen = rt.block_on(consume(channel));
    REQUIRE(seen == std::vector<int>{7});
}

TEST_CASE("send on a closed channel yields false") {
    weave::Runtime rt({.threads = 1});
    Channel<int> channel(1);
    channel.close();
    auto body = [](Channel<int> c) -> Task<bool> { co_return co_await c.send(1); };
    REQUIRE_FALSE(rt.block_on(body(channel)));
}
