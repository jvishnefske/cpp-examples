// weave::Topic<T> - publish/subscribe.
//
// A hot stream: each subscriber gets every value published after it
// subscribed, through its own bounded Channel. A subscription *is* a Flow, so
// everything that works on a dataset (map, window, scan, collect) works on a
// live topic too. When the last Topic handle goes away the topic closes and
// every subscriber's flow ends after draining.
#pragma once

#include "weave/channel.hpp"
#include "weave/flow.hpp"
#include "weave/task.hpp"
#include "weave/value.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace weave {

namespace detail {

template <class T> struct TopicCore {
    explicit TopicCore(std::size_t cap) : capacity(cap) {}
    std::mutex mutex;
    std::size_t capacity;
    bool closed = false;
    std::vector<Channel<Event<T>>> subscribers;

    std::vector<Channel<Event<T>>> snapshot() {
        std::scoped_lock lock(mutex);
        return subscribers;
    }

    void prune() {
        std::scoped_lock lock(mutex);
        std::erase_if(subscribers, [](const Channel<Event<T>> &c) { return c.closed(); });
    }

    /// Close every subscriber. Cannot fail, like Channel::close.
    void close() noexcept {
        std::vector<Channel<Event<T>>> all;
        {
            std::scoped_lock lock(mutex);
            closed = true;
            all.swap(subscribers);
        }
        for (auto &c : all) {
            c.close();
        }
    }
};

template <class T> struct TopicOwner {
    explicit TopicOwner(std::size_t capacity) : core(std::make_shared<TopicCore<T>>(capacity)) {}
    TopicOwner(const TopicOwner &) = delete;
    TopicOwner &operator=(const TopicOwner &) = delete;
    TopicOwner(TopicOwner &&) = delete;
    TopicOwner &operator=(TopicOwner &&) = delete;
    ~TopicOwner() { core->close(); }
    std::shared_ptr<TopicCore<T>> core;
};

/// Keeps a subscriber channel open while any copy of its Flow exists.
template <class T> struct Subscription {
    explicit Subscription(Channel<Event<T>> c) : channel(std::move(c)) {}
    Subscription(const Subscription &) = delete;
    Subscription &operator=(const Subscription &) = delete;
    Subscription(Subscription &&) = delete;
    Subscription &operator=(Subscription &&) = delete;
    ~Subscription() { channel.close(); }
    Channel<Event<T>> channel;
};

template <class T> class SubscriptionSource final : public Puller<T> {
  public:
    explicit SubscriptionSource(std::shared_ptr<Subscription<T>> subscription)
        : subscription_(std::move(subscription)) {}
    Task<std::optional<Item<T>>> next() override {
        std::optional<Event<T>> event = co_await subscription_->channel.receive();
        if (!event) {
            co_return std::nullopt;
        }
        co_return Item<T>{std::move(*event)};
    }

  private:
    std::shared_ptr<Subscription<T>> subscription_;
};

template <class T> Task<std::size_t> publish(std::shared_ptr<TopicCore<T>> core, Event<T> event) {
    std::size_t delivered = 0;
    bool any_closed = false;
    for (auto &subscriber : core->snapshot()) {
        if (co_await subscriber.send(event)) {
            ++delivered;
        } else {
            any_closed = true;
        }
    }
    if (any_closed) {
        core->prune();
    }
    co_return delivered;
}

} // namespace detail

template <Value T> class Topic {
    static_assert(std::copy_constructible<T>, "weave::Topic<T>: every subscriber gets its own copy, so T must be "
                                              "copyable (wrap large payloads in std::shared_ptr<const X>).");

  public:
    /// `capacity`: how many values each subscriber may fall behind before
    /// publish waits for it.
    explicit Topic(std::size_t capacity = 64) : owner_(std::make_shared<detail::TopicOwner<T>>(capacity)) {}

    /// Deliver to every current subscriber, waiting for slow ones. Yields the
    /// number of subscribers reached.
    [[nodiscard]] Task<std::size_t> publish(T value) const { return publish(std::move(value), weave::now()); }
    [[nodiscard]] Task<std::size_t> publish(T value, Timestamp at) const {
        return detail::publish<T>(owner_->core, Event<T>{at, std::move(value)});
    }

    /// Deliver without waiting; subscribers that are full miss this value.
    std::size_t try_publish(T value) const {
        const Event<T> event{weave::now(), std::move(value)};
        std::size_t delivered = 0;
        for (auto &subscriber : owner_->core->snapshot()) {
            if (subscriber.try_send(event)) {
                ++delivered;
            }
        }
        return delivered;
    }

    /// Subscribe now: the returned Flow sees every value published from this
    /// point on. Copies of the Flow share one subscription.
    [[nodiscard]] Flow<T> subscribe() const {
        auto &core = *owner_->core;
        Channel<Event<T>> channel(core.capacity);
        {
            std::scoped_lock lock(core.mutex);
            if (core.closed) {
                channel.close();
            } else {
                core.subscribers.push_back(channel);
            }
        }
        auto subscription = std::make_shared<detail::Subscription<T>>(std::move(channel));
        return Flow<T>([subscription]() -> detail::PullerPtr<T> {
            return std::make_unique<detail::SubscriptionSource<T>>(subscription);
        });
    }

    /// Close the topic: subscribers drain what they have and then end.
    void close() const { owner_->core->close(); }

    /// Subscribers that are still listening.
    [[nodiscard]] std::size_t subscribers() const {
        owner_->core->prune();
        std::scoped_lock lock(owner_->core->mutex);
        return owner_->core->subscribers.size();
    }

  private:
    std::shared_ptr<detail::TopicOwner<T>> owner_;
};

} // namespace weave
