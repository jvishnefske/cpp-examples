// weave::Channel<T> - bounded, multi-producer multi-consumer, awaitable queue.
//
// The mailbox of every actor and the queue behind every pub/sub subscription.
// A full channel suspends senders (back-pressure); an empty one suspends
// receivers. Closing wakes everyone: receivers still drain what is queued and
// then get std::nullopt; senders get false.
#pragma once

#include "weave/runtime.hpp"
#include "weave/value.hpp"

#include <coroutine>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace weave {

template <Value T> class Channel {
    struct ReceiveWaiter {
        std::optional<T> item{};
        std::coroutine_handle<> handle{};
        detail::Executor resume_on{};
    };
    struct SendWaiter {
        T item;
        bool accepted = false;
        std::coroutine_handle<> handle{};
        detail::Executor resume_on{};
    };
    struct Wake {
        std::coroutine_handle<> handle{};
        detail::Executor on{};
    };

    struct State {
        explicit State(std::size_t cap) : capacity(cap) {}
        std::mutex mutex;
        std::size_t capacity;
        bool closed = false;
        std::deque<T> items;
        std::deque<ReceiveWaiter *> receivers;
        std::deque<SendWaiter *> senders;
    };

    static void wake(std::vector<Wake> &wakes) {
        for (auto &w : wakes) {
            w.on.post([handle = w.handle] { handle.resume(); });
        }
    }

  public:
    explicit Channel(std::size_t capacity = 64) : state_(std::make_shared<State>(capacity)) {
        if (capacity == 0) {
            throw std::invalid_argument("weave::Channel: capacity must be at least 1");
        }
    }

    /// Queue `item` without waiting. Returns false if the channel is full or closed.
    [[nodiscard]] bool try_send(T item) const {
        std::vector<Wake> wakes;
        bool sent = false;
        {
            std::scoped_lock lock(state_->mutex);
            sent = deliver_to(*state_, item, wakes);
        }
        wake(wakes);
        return sent;
    }

    /// `co_await ch.send(item)`: waits while the channel is full. Yields false
    /// if the channel is closed (the item is dropped).
    auto send(T item) const {
        struct Awaiter {
            std::shared_ptr<State> state;
            SendWaiter waiter;
            bool await_ready() const noexcept { return false; }
            bool await_suspend(std::coroutine_handle<> awaiting) {
                detail::Executor on = detail::Executor::current_or_throw();
                std::vector<Wake> wakes;
                {
                    std::scoped_lock lock(state->mutex);
                    if (state->closed) {
                        waiter.accepted = false;
                    } else if (deliver_to(*state, waiter.item, wakes)) {
                        waiter.accepted = true;
                    } else {
                        waiter.handle = awaiting;
                        waiter.resume_on = std::move(on);
                        state->senders.push_back(&waiter);
                        return true;
                    }
                }
                wake(wakes);
                return false;
            }
            bool await_resume() const noexcept { return waiter.accepted; }
        };
        return Awaiter{state_, SendWaiter{std::move(item)}};
    }

    /// `co_await ch.receive()`: the next item, or std::nullopt once the channel
    /// is closed and drained.
    auto receive() const {
        struct Awaiter {
            std::shared_ptr<State> state;
            ReceiveWaiter waiter;
            bool await_ready() const noexcept { return false; }
            bool await_suspend(std::coroutine_handle<> awaiting) {
                detail::Executor on = detail::Executor::current_or_throw();
                std::vector<Wake> wakes;
                {
                    std::scoped_lock lock(state->mutex);
                    if (!state->items.empty()) {
                        waiter.item.emplace(std::move(state->items.front()));
                        state->items.pop_front();
                        admit_sender_locked(*state, wakes);
                    } else if (!state->closed) {
                        waiter.handle = awaiting;
                        waiter.resume_on = std::move(on);
                        state->receivers.push_back(&waiter);
                        return true;
                    }
                }
                wake(wakes);
                return false;
            }
            std::optional<T> await_resume() { return std::move(waiter.item); }
        };
        return Awaiter{state_, ReceiveWaiter{}};
    }

    /// Stop accepting items. Queued items can still be received. Closing
    /// cannot fail: if the runtime cannot even queue the wake-ups (out of
    /// memory), the program terminates rather than leave a waiter stuck.
    void close() const noexcept {
        std::deque<ReceiveWaiter *> receivers;
        std::deque<SendWaiter *> senders;
        {
            std::scoped_lock lock(state_->mutex);
            if (state_->closed) {
                return;
            }
            state_->closed = true;
            receivers.swap(state_->receivers);
            senders.swap(state_->senders);
        }
        for (const ReceiveWaiter *r : receivers) {
            r->resume_on.post([handle = r->handle] { handle.resume(); });
        }
        for (SendWaiter *s : senders) {
            s->accepted = false;
            s->resume_on.post([handle = s->handle] { handle.resume(); });
        }
    }

    [[nodiscard]] bool closed() const {
        std::scoped_lock lock(state_->mutex);
        return state_->closed;
    }

    [[nodiscard]] std::size_t size() const {
        std::scoped_lock lock(state_->mutex);
        return state_->items.size();
    }

  private:
    /// Hand `item` to a waiting receiver or queue it. Caller holds the lock.
    static bool deliver_to(State &state, T &item, std::vector<Wake> &wakes) {
        if (state.closed) {
            return false;
        }
        if (!state.receivers.empty()) {
            ReceiveWaiter *r = state.receivers.front();
            state.receivers.pop_front();
            r->item.emplace(std::move(item));
            wakes.push_back({r->handle, r->resume_on});
            return true;
        }
        if (state.items.size() < state.capacity) {
            state.items.push_back(std::move(item));
            return true;
        }
        return false;
    }

    /// After a receive freed a slot, move one waiting sender's item in.
    static void admit_sender_locked(State &state, std::vector<Wake> &wakes) {
        if (state.senders.empty()) {
            return;
        }
        SendWaiter *s = state.senders.front();
        state.senders.pop_front();
        state.items.push_back(std::move(s->item));
        s->accepted = true;
        wakes.push_back({s->handle, s->resume_on});
    }

    std::shared_ptr<State> state_;
};

} // namespace weave
