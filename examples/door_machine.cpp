// A state machine is an actor whose state is the machine's state and whose
// messages are its inputs. Inputs are applied one at a time; every new state
// is published, so other parts of the program can react to transitions as a
// stream.
#include "weave/weave.hpp"

#include <exception>
#include <format>
#include <iostream>
#include <string>
#include <variant>
#include <vector>

namespace {

struct Open {};
struct Closed {};
struct Locked {
    std::string code;
    int failed_attempts = 0;
};
struct Alarm {};
using Door = std::variant<Open, Closed, Locked, Alarm>;

struct Push {};
struct Pull {};
struct Lock {
    std::string code;
};
struct Unlock {
    std::string code;
};
struct Reset {};
using Input = std::variant<Push, Pull, Lock, Unlock, Reset>;

Door transition(Door door, Input input) {
    return std::visit(weave::overloaded{
                          [](Open, Push) -> Door { return Closed{}; },
                          [](Closed, Pull) -> Door { return Open{}; },
                          [](Closed, const Lock &l) -> Door { return Locked{l.code}; },
                          [](Locked locked, const Unlock &u) -> Door {
                              if (u.code == locked.code) {
                                  return Closed{};
                              }
                              if (++locked.failed_attempts >= 3) {
                                  return Alarm{};
                              }
                              return locked;
                          },
                          [](Alarm, Reset) -> Door { return Closed{}; },
                          [](auto unchanged, const auto &) -> Door { return unchanged; },
                      },
                      std::move(door), std::move(input));
}

std::string describe(const Door &door) {
    return std::visit(weave::overloaded{
                          [](const Open &) { return std::string("open"); },
                          [](const Closed &) { return std::string("closed"); },
                          [](const Locked &l) { return std::format("locked ({} bad codes)", l.failed_attempts); },
                          [](const Alarm &) { return std::string("ALARM"); },
                      },
                      door);
}

weave::Task<void> operate(weave::Machine<Door, Input> door) {
    const std::vector<Input> inputs{Push{},         Lock{"2468"}, Unlock{"1111"}, Unlock{"2222"},
                                    Unlock{"3333"}, Reset{},      Pull{}};
    for (const Input &input : inputs) {
        (void)co_await door.call(input);
    }
}

weave::Task<int> run(weave::Machine<Door, Input> door) {
    // An observer that counts alarms, written as an ordinary stream.
    auto alarms = weave::start(door.transitions()
                                   .filter([](const Door &d) { return std::holds_alternative<Alarm>(d); })
                                   .fold(0, [](int n, const Door &) { return n + 1; }));
    auto log = weave::start(door.transitions().map(describe).collect());

    co_await operate(std::move(door));
    // The transition streams end once the machine and every handle are gone.
    const auto seen = co_await std::move(log);
    const int alarm_count = co_await std::move(alarms);

    for (const auto &line : seen) {
        std::cout << std::format("door is {}\n", line);
    }
    co_return (alarm_count == 1 && seen.size() == 7 && seen.back() == "open") ? 0 : 1;
}

} // namespace

namespace {

int program() {
    weave::Runtime runtime;
    return runtime.block_on(run(weave::spawn_machine<Input>(runtime, Door{Open{}}, transition)));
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
