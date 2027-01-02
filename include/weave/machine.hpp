// weave::spawn_machine - state machines as actors.
//
// A state machine is an actor whose state is the machine's state and whose
// handler is the transition function `next = transition(current, input)`.
// Every transition is answered to the caller (request/response) and published
// on a Topic (pub/sub), so observers use the same Flow operators as any other
// stream. Model the states as a std::variant and the transition with
// weave::overloaded or std::visit.
#pragma once

#include "weave/actor.hpp"
#include "weave/flow.hpp"
#include "weave/fwd.hpp"
#include "weave/runtime.hpp"
#include "weave/task.hpp"
#include "weave/topic.hpp"
#include "weave/value.hpp"

#include <type_traits>
#include <utility>

namespace weave {

/// Build a visitor from lambdas: `std::visit(weave::overloaded{...}, v)`.
template <class... Fs> struct overloaded : Fs... {
    using Fs::operator()...;
};

namespace detail {

template <class State> struct MachineCell {
    State current;
    Topic<State> changes;
};

template <class State, class Input, class Transition> struct MachineStep {
    [[no_unique_address]] Transition transition;

    Task<State> operator()(MachineCell<State> &cell, Input input) {
        State next = co_await call_stage(transition, State(cell.current), std::move(input));
        cell.current = next;
        co_await cell.changes.publish(std::move(next));
        co_return cell.current;
    }
};

} // namespace detail

/// A running state machine. Copyable handle; the machine stops when the last
/// copy is dropped.
template <Value State, Value Input> class Machine {
  public:
    /// Apply `input` and get the state it led to.
    [[nodiscard]] Task<State> call(Input input) const { return address_.call(std::move(input)); }
    /// Apply `input` without waiting for the result.
    [[nodiscard]] Task<bool> send(Input input) const { return address_.send(std::move(input)); }
    /// Every state the machine enters from now on.
    [[nodiscard]] Flow<State> transitions() const { return changes_.subscribe(); }
    [[nodiscard]] const Address<Input, State> &address() const noexcept { return address_; }

    /// Made by spawn_machine.
    Machine(Address<Input, State> address, Topic<State> changes)
        : address_(std::move(address)), changes_(std::move(changes)) {}

  private:
    Address<Input, State> address_;
    Topic<State> changes_;
};

/// Start a state machine. `transition(State current, Input input)` returns the
/// next State, directly or as a weave::Task<State>.
template <Value Input, Value State, class Transition>
Machine<State, Input> spawn_machine(const Runtime &rt, State initial, Transition transition,
                                    ActorOptions options = {}) {
    static_assert(std::copy_constructible<State>, "weave::spawn_machine: State must be copyable");
    static_assert(std::is_invocable_v<Transition &, State, Input>,
                  "weave::spawn_machine<Input>: transition must be callable as transition(State, Input)");
    Topic<State> changes;
    auto address = spawn<Input>(rt, detail::MachineCell<State>{std::move(initial), changes},
                                detail::MachineStep<State, Input, Transition>{std::move(transition)}, options);
    return Machine<State, Input>(std::move(address), std::move(changes));
}

} // namespace weave
