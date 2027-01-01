#include "weave/machine.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <variant>
#include <vector>

using weave::Task;

namespace {
namespace door {

struct Open {};
struct Closed {};
struct Locked {
    std::string code;
};
using State = std::variant<Open, Closed, Locked>;

struct Push {};
struct Pull {};
struct Lock {
    std::string code;
};
struct Unlock {
    std::string code;
};
using Input = std::variant<Push, Pull, Lock, Unlock>;

State step(State current, Input input) {
    return std::visit(weave::overloaded{
                          [](Open, Push) -> State { return Closed{}; },
                          [](Closed, Pull) -> State { return Open{}; },
                          [](Closed, const Lock &l) -> State { return Locked{l.code}; },
                          [](const Locked &s, const Unlock &u) -> State {
                              if (s.code == u.code) {
                                  return Closed{};
                              }
                              return s;
                          },
                          [](const auto &s, const auto &) -> State { return s; },
                      },
                      std::move(current), std::move(input));
}

std::string name(const State &s) {
    return std::visit(weave::overloaded{[](const Open &) { return std::string("open"); },
                                        [](const Closed &) { return std::string("closed"); },
                                        [](const Locked &) { return std::string("locked"); }},
                      s);
}

} // namespace door
} // namespace

TEST_CASE("a state machine applies inputs in order") {
    weave::Runtime rt({.threads = 2});
    auto machine = weave::spawn_machine<door::Input>(rt, door::State{door::Open{}}, door::step);
    auto drive = [](weave::Machine<door::State, door::Input> m) -> Task<std::vector<std::string>> {
        std::vector<std::string> seen;
        seen.push_back(door::name(co_await m.call(door::Push{})));
        seen.push_back(door::name(co_await m.call(door::Lock{"1234"})));
        seen.push_back(door::name(co_await m.call(door::Pull{})));
        seen.push_back(door::name(co_await m.call(door::Unlock{"0000"})));
        seen.push_back(door::name(co_await m.call(door::Unlock{"1234"})));
        co_return seen;
    };
    REQUIRE(rt.block_on(drive(machine)) == std::vector<std::string>{"closed", "locked", "locked", "locked", "closed"});
}

TEST_CASE("transitions can be observed as a stream") {
    weave::Runtime rt({.threads = 2});
    auto counter = weave::spawn_machine<int>(rt, 0, [](int state, int delta) { return state + delta; });
    auto observed = counter.transitions();
    auto run = [](weave::Machine<int, int> m, weave::Flow<int> seen) -> Task<std::vector<int>> {
        std::vector<Task<std::vector<int>>> both;
        both.push_back(seen.collect());
        both.push_back([](weave::Machine<int, int> inner) -> Task<std::vector<int>> {
            (void)co_await inner.call(1);
            (void)co_await inner.call(2);
            (void)co_await inner.call(3);
            co_return std::vector<int>{};
        }(std::move(m)));
        auto results = co_await weave::when_all(std::move(both));
        co_return std::move(results[0]);
    };
    // The stream ends when the machine and every handle to it are gone.
    auto handle = std::move(counter);
    const auto seen = rt.block_on(run(std::move(handle), std::move(observed)));
    REQUIRE(seen == std::vector<int>{1, 3, 6});
}
