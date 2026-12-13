// weave::spawn / weave::Address - actors with fire-and-forget and request/response.
//
// An actor is a piece of state plus a handler, processed one message at a time
// on its own strand. Because only the actor touches its state, the handler may
// take `State&` and keep it across co_await without locks or lifetime worries:
// the state lives exactly as long as the actor.
//
//   auto counter = weave::spawn<int>(rt, 0, [](int &total, int add) { return total += add; });
//   co_await counter.send(5);            // fire and forget
//   int now = co_await counter.call(1);  // request/response: 6
//
// The actor stops when the last Address is dropped (or stop() is called): it
// finishes the messages already queued, then destroys its state.
#pragma once

#include "weave/channel.hpp"
#include "weave/flow.hpp"
#include "weave/fwd.hpp"
#include "weave/runtime.hpp"
#include "weave/task.hpp"
#include "weave/value.hpp"

#include <cstddef>
#include <exception>
#include <memory>
#include <type_traits>
#include <utility>

namespace weave {

struct ActorOptions {
    /// Messages that may wait in the mailbox before senders are suspended.
    std::size_t mailbox = 64;
};

namespace detail {

template <class Msg, class Res> struct Envelope {
    Event<Msg> event;
    std::shared_ptr<Shared<lift_void_t<Res>>> reply;
};

template <class Msg, class Res> struct ActorLink {
    explicit ActorLink(Channel<Envelope<Msg, Res>> c) : inbox(std::move(c)) {}
    ActorLink(const ActorLink &) = delete;
    ActorLink &operator=(const ActorLink &) = delete;
    ActorLink(ActorLink &&) = delete;
    ActorLink &operator=(ActorLink &&) = delete;
    ~ActorLink() { inbox.close(); }
    Channel<Envelope<Msg, Res>> inbox;
};

/// How the handler wants the message: `(State&, Msg)` or `(State&, Event<Msg>)`.
template <class H, class S, class M>
concept TakesMessage = std::is_invocable_v<H &, S &, M>;
template <class H, class S, class M>
concept TakesEvent = !TakesMessage<H, S, M> && std::is_invocable_v<H &, S &, Event<M>>;

template <class H, class S, class M> struct handler_result;
template <class H, class S, class M>
    requires TakesMessage<H, S, M>
struct handler_result<H, S, M> {
    using type = typename unwrap_task<std::invoke_result_t<H &, S &, M>>::type;
};
template <class H, class S, class M>
    requires TakesEvent<H, S, M>
struct handler_result<H, S, M> {
    using type = typename unwrap_task<std::invoke_result_t<H &, S &, Event<M>>>::type;
};

/// `e` lives in the actor loop's frame until the handler's task finishes, so a
/// coroutine handler may even take the message by const reference.
template <class H, class S, class M>
Task<typename handler_result<H, S, M>::type> invoke_handler(H &h, S &s, Event<M> &e) {
    if constexpr (TakesMessage<H, S, M>) {
        return call_stage(h, s, std::move(e.value));
    } else {
        return call_stage(h, s, std::move(e));
    }
}

template <class Msg, class Res, class State, class Handler>
Task<void> actor_loop(Channel<Envelope<Msg, Res>> inbox, State state, Handler handler) {
    while (std::optional<Envelope<Msg, Res>> envelope = co_await inbox.receive()) {
        auto reply = std::move(envelope->reply);
        try {
            if constexpr (std::is_void_v<Res>) {
                co_await invoke_handler<Handler, State, Msg>(handler, state, envelope->event);
                if (reply) {
                    reply->set_value(Unit{});
                }
            } else {
                Res result = co_await invoke_handler<Handler, State, Msg>(handler, state, envelope->event);
                if (reply) {
                    reply->set_value(std::move(result));
                }
            }
        } catch (...) {
            if (reply) {
                reply->set_error(std::current_exception());
            } else {
                Executor::current_or_throw().report(std::current_exception());
            }
        }
    }
}

template <class Msg, class Res> Task<bool> send(std::shared_ptr<ActorLink<Msg, Res>> link, Event<Msg> event) {
    if (!link) {
        co_return false;
    }
    co_return co_await link->inbox.send(Envelope<Msg, Res>{std::move(event), nullptr});
}

template <class Msg, class Res> Task<Res> call(std::shared_ptr<ActorLink<Msg, Res>> link, Event<Msg> event) {
    if (!link) {
        throw Stopped("weave: call on an empty Address");
    }
    auto reply = std::make_shared<Shared<lift_void_t<Res>>>();
    if (!co_await link->inbox.send(Envelope<Msg, Res>{std::move(event), reply})) {
        throw Stopped("weave: call on an actor that has stopped");
    }
    if constexpr (std::is_void_v<Res>) {
        co_await reply->wait();
    } else {
        co_return co_await reply->wait();
    }
}

} // namespace detail

/// A copyable handle to an actor. `Res` is what the handler returns.
template <Value Msg, class Res> class Address {
    static_assert(std::is_void_v<Res> || Value<Res>, "weave::Address: the handler must return an owning value");

  public:
    using message_type = Msg;
    using result_type = Res;

    Address() = default;

    /// Queue a message, waiting while the mailbox is full. False if the actor stopped.
    [[nodiscard]] Task<bool> send(Msg message) const { return send(std::move(message), weave::now()); }
    [[nodiscard]] Task<bool> send(Msg message, Timestamp at) const {
        return detail::send<Msg, Res>(link_, Event<Msg>{at, std::move(message)});
    }

    /// Queue a message without waiting. False if the mailbox is full or the actor stopped.
    [[nodiscard]] bool try_send(Msg message) const {
        return link_ &&
               link_->inbox.try_send(detail::Envelope<Msg, Res>{Event<Msg>{weave::now(), std::move(message)}, nullptr});
    }

    /// Request/response: queue a message and wait for the handler's result.
    /// An exception thrown by the handler is rethrown here. Throws
    /// weave::Stopped if the actor has stopped.
    [[nodiscard]] Task<Res> call(Msg message) const {
        return detail::call<Msg, Res>(link_, Event<Msg>{weave::now(), std::move(message)});
    }

    /// Stop accepting messages; queued ones are still handled.
    void stop() const {
        if (link_) {
            link_->inbox.close();
        }
    }

    explicit operator bool() const noexcept { return static_cast<bool>(link_); }

  private:
    template <Value M, Value S, class H> friend auto spawn_on(const detail::Executor &, S, H, ActorOptions);

    explicit Address(std::shared_ptr<detail::ActorLink<Msg, Res>> link) : link_(std::move(link)) {}
    std::shared_ptr<detail::ActorLink<Msg, Res>> link_;
};

/// Start an actor on a new strand of the executor. Prefer `spawn`.
template <Value Msg, Value State, class Handler>
auto spawn_on(const detail::Executor &on, State initial, Handler handler, ActorOptions options) {
    static_assert(detail::TakesMessage<Handler, State, Msg> || detail::TakesEvent<Handler, State, Msg>,
                  "weave::spawn<Msg>: the handler must be callable as handler(State&, Msg) or "
                  "handler(State&, weave::Event<Msg>), returning a value, void, or weave::Task<...>.");
    static_assert(std::move_constructible<Handler>, "weave::spawn: the handler must be movable");
    using Res = typename detail::handler_result<Handler, State, Msg>::type;
    using Link = detail::ActorLink<Msg, Res>;

    Channel<detail::Envelope<Msg, Res>> inbox(options.mailbox);
    auto link = std::make_shared<Link>(inbox);
    const detail::Executor strand = on.fork();
    detail::start_root(
        strand, detail::actor_loop<Msg, Res, State, Handler>(std::move(inbox), std::move(initial), std::move(handler)),
        [strand](const std::exception_ptr &error) {
            if (error) {
                strand.report(error);
            }
        });
    return Address<Msg, Res>(std::move(link));
}

/// Start an actor on `rt`.
template <Value Msg, Value State, class Handler>
auto spawn(const Runtime &rt, State initial, Handler handler, ActorOptions options = {}) {
    return spawn_on<Msg>(rt.executor(), std::move(initial), std::move(handler), options);
}

/// Start an actor from inside a running task (on the same runtime).
template <Value Msg, Value State, class Handler> auto spawn(State initial, Handler handler, ActorOptions options = {}) {
    return spawn_on<Msg>(detail::Executor::current_or_throw(), std::move(initial), std::move(handler), options);
}

namespace detail {
template <class T, class Res> Task<void> forward_to(MakePuller<T> make, Address<T, Res> sink) {
    PullerPtr<T> puller = make();
    while (std::optional<Item<T>> item = co_await puller->next()) {
        if (auto *event = std::get_if<Event<T>>(&*item)) {
            if (!co_await sink.send(std::move(event->value), event->time)) {
                throw Stopped("weave: Flow::to target actor has stopped");
            }
        }
    }
}
} // namespace detail

template <Value T> template <class Res> Task<void> Flow<T>::to(Address<T, Res> sink) const {
    return detail::forward_to<T, Res>(make_, std::move(sink));
}

} // namespace weave
