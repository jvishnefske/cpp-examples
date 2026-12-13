// weave::Flow<T> - one stream abstraction for event time and data-set space.
//
// A Flow is an immutable, copyable *description* of a stream of Event<T>.
// Nothing runs until a terminal (collect, fold, for_each, to) is awaited, and
// every run gets its own copy of every stage, so one Flow can be run over a
// stored dataset today and over live data tomorrow.
//
//  * Data-set space: Flow::from(vector) - a bounded stream whose time axis is
//    the element position (or a key you choose). map(f, Parallel{n}) spreads
//    the work over the pool and keeps the input order.
//  * Event time: Topic::subscribe(), Flow::generate(next) - an unbounded
//    stream stamped with wall-clock time. window(span, lateness) groups by
//    event time and closes a window once the watermark passes its end.
//
// The same operators apply to both, which is the point: a pipeline is written
// once.
#pragma once

#include "weave/fwd.hpp"
#include "weave/runtime.hpp"
#include "weave/task.hpp"
#include "weave/value.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace weave {

/// The values whose event time fell in [start, end).
template <Value T> struct Window {
    Timestamp start{};
    Timestamp end{};
    std::vector<T> values;
    /// Events dropped since the previous window because they arrived after the
    /// watermark had already closed their window.
    std::size_t late = 0;
};

/// Run a map stage on the thread pool with up to `max_in_flight` elements in
/// progress at once (0: one per hardware thread). Output order is kept.
struct Parallel {
    std::size_t max_in_flight = 0;
};

namespace detail {

template <class T> using Item = std::variant<Event<T>, Watermark>;

template <class T> class Puller {
  public:
    Puller() = default;
    Puller(const Puller &) = delete;
    Puller &operator=(const Puller &) = delete;
    Puller(Puller &&) = delete;
    Puller &operator=(Puller &&) = delete;
    virtual ~Puller() = default;
    /// The next item, or std::nullopt at the end of the stream.
    virtual Task<std::optional<Item<T>>> next() = 0;
};

template <class T> using PullerPtr = std::unique_ptr<Puller<T>>;
template <class T> using MakePuller = std::function<PullerPtr<T>()>;

/// Result type of applying a stage function: unwraps Task<U> to U.
template <class R> struct unwrap_task {
    using type = R;
    static constexpr bool async = false;
};
template <class U> struct unwrap_task<Task<U>> {
    using type = U;
    static constexpr bool async = true;
};

// A static member of a class template rather than a free function template, so
// that a coroutine frame over a user's internal-linkage type gets internal
// linkage too (gcc's -Wsubobject-linkage).
template <class U> struct Ready {
    static Task<U> of(U value) { co_return value; }
};
inline Task<void> ready_void() { co_return; }

/// Call `f(args...)` and return a Task for the result: the coroutine's own Task
/// when `f` is a coroutine, otherwise an already-finished Task holding the
/// value. Not a coroutine itself, so it never holds on to its arguments.
template <class F, class... A>
auto call_stage(F &f, A &&...args) -> Task<typename unwrap_task<std::invoke_result_t<F &, A...>>::type> {
    using R = std::invoke_result_t<F &, A...>;
    if constexpr (unwrap_task<R>::async) {
        return std::invoke(f, std::forward<A>(args)...);
    } else if constexpr (std::is_void_v<R>) {
        std::invoke(f, std::forward<A>(args)...);
        return ready_void();
    } else {
        return Ready<R>::of(std::invoke(f, std::forward<A>(args)...));
    }
}

inline Timestamp window_start(Timestamp t, Duration span) noexcept {
    const auto d = t.time_since_epoch().count();
    const auto s = span.count();
    auto q = d / s;
    if (d % s < 0) {
        --q;
    }
    return Timestamp{Duration{q * s}};
}

inline Timestamp saturating_add(Timestamp t, Duration d) noexcept {
    if (t > Timestamp::max() - d) {
        return Timestamp::max();
    }
    return t + d;
}

inline Timestamp saturating_sub(Timestamp t, Duration d) noexcept {
    if (t < Timestamp::min() + d) {
        return Timestamp::min();
    }
    return t - d;
}

template <class T> class VectorSource final : public Puller<T> {
  public:
    explicit VectorSource(std::shared_ptr<const std::vector<Event<T>>> events) : events_(std::move(events)) {}
    Task<std::optional<Item<T>>> next() override {
        if (index_ < events_->size()) {
            co_return Item<T>{(*events_)[index_++]};
        }
        if (!finished_) {
            finished_ = true;
            co_return Item<T>{Watermark{Timestamp::max()}};
        }
        co_return std::nullopt;
    }

  private:
    std::shared_ptr<const std::vector<Event<T>>> events_;
    std::size_t index_ = 0;
    bool finished_ = false;
};

template <class T, class Next> class GenerateSource final : public Puller<T> {
  public:
    explicit GenerateSource(Next next) : next_(std::move(next)) {}
    Task<std::optional<Item<T>>> next() override {
        std::optional<T> value = co_await call_stage(next_);
        if (!value) {
            co_return std::nullopt;
        }
        co_return Item<T>{Event<T>{weave::now(), std::move(*value)}};
    }

  private:
    Next next_;
};

template <class T, class U, class F> class MapStage final : public Puller<U> {
  public:
    MapStage(PullerPtr<T> upstream, F f) : upstream_(std::move(upstream)), f_(std::move(f)) {}
    Task<std::optional<Item<U>>> next() override {
        std::optional<Item<T>> item = co_await upstream_->next();
        if (!item) {
            co_return std::nullopt;
        }
        if (auto *mark = std::get_if<Watermark>(&*item)) {
            co_return Item<U>{*mark};
        }
        auto &event = std::get<Event<T>>(*item);
        U mapped = co_await call_stage(f_, std::move(event.value));
        co_return Item<U>{Event<U>{event.time, std::move(mapped)}};
    }

  private:
    PullerPtr<T> upstream_;
    [[no_unique_address]] F f_;
};

template <class T, class U, class F> class ParallelMapStage final : public Puller<U> {
  public:
    ParallelMapStage(PullerPtr<T> upstream, F f, std::size_t limit)
        : upstream_(std::move(upstream)), f_(std::move(f)), limit_(limit) {}

    Task<std::optional<Item<U>>> next() override {
        while (!upstream_done_ && in_flight_ < limit_ && pending_.size() < 2 * limit_) {
            std::optional<Item<T>> item = co_await upstream_->next();
            if (!item) {
                upstream_done_ = true;
            } else if (auto *mark = std::get_if<Watermark>(&*item)) {
                pending_.emplace_back(*mark);
            } else {
                auto &event = std::get<Event<T>>(*item);
                // Each element gets its own copy of f: no state is shared
                // between threads, so a stage cannot race with itself.
                auto slot = start_child(Executor::current_or_throw(), apply(f_, std::move(event.value)));
                pending_.emplace_back(Running{event.time, std::move(slot)});
                ++in_flight_;
            }
        }
        if (pending_.empty()) {
            co_return std::nullopt;
        }
        Slot front = std::move(pending_.front());
        pending_.pop_front();
        if (auto *mark = std::get_if<Watermark>(&front)) {
            co_return Item<U>{*mark};
        }
        auto &running = std::get<Running>(front);
        --in_flight_;
        U mapped = co_await running.result->wait();
        co_return Item<U>{Event<U>{running.time, std::move(mapped)}};
    }

  private:
    static Task<U> apply(F f, T value) { co_return co_await call_stage(f, std::move(value)); }

    struct Running {
        Timestamp time;
        std::shared_ptr<Shared<U>> result;
    };
    using Slot = std::variant<Watermark, Running>;

    PullerPtr<T> upstream_;
    [[no_unique_address]] F f_;
    std::size_t limit_;
    std::size_t in_flight_ = 0;
    bool upstream_done_ = false;
    std::deque<Slot> pending_;
};

template <class T, class P> class FilterStage final : public Puller<T> {
  public:
    FilterStage(PullerPtr<T> upstream, P keep) : upstream_(std::move(upstream)), keep_(std::move(keep)) {}
    Task<std::optional<Item<T>>> next() override {
        while (true) {
            std::optional<Item<T>> item = co_await upstream_->next();
            if (!item || std::holds_alternative<Watermark>(*item)) {
                co_return item;
            }
            const auto &event = std::get<Event<T>>(*item);
            const bool kept = co_await call_stage(keep_, event.value);
            if (kept) {
                co_return item;
            }
        }
    }

  private:
    PullerPtr<T> upstream_;
    [[no_unique_address]] P keep_;
};

template <class T, class A, class F> class ScanStage final : public Puller<A> {
  public:
    ScanStage(PullerPtr<T> upstream, A initial, F f)
        : upstream_(std::move(upstream)), acc_(std::move(initial)), f_(std::move(f)) {}
    Task<std::optional<Item<A>>> next() override {
        std::optional<Item<T>> item = co_await upstream_->next();
        if (!item) {
            co_return std::nullopt;
        }
        if (auto *mark = std::get_if<Watermark>(&*item)) {
            co_return Item<A>{*mark};
        }
        auto &event = std::get<Event<T>>(*item);
        acc_ = co_await call_stage(f_, acc_, std::move(event.value));
        co_return Item<A>{Event<A>{event.time, acc_}};
    }

  private:
    PullerPtr<T> upstream_;
    A acc_;
    [[no_unique_address]] F f_;
};

template <class T> class WindowStage final : public Puller<Window<T>> {
  public:
    WindowStage(PullerPtr<T> upstream, Duration span, Duration lateness)
        : upstream_(std::move(upstream)), span_(span), lateness_(lateness) {}

    Task<std::optional<Item<Window<T>>>> next() override {
        while (ready_.empty() && !finished_) {
            std::optional<Item<T>> item = co_await upstream_->next();
            if (!item) {
                advance(Timestamp::max());
                finished_ = true;
            } else if (auto *mark = std::get_if<Watermark>(&*item)) {
                advance(mark->time);
            } else {
                accept(std::get<Event<T>>(std::move(*item)));
            }
        }
        if (ready_.empty()) {
            co_return std::nullopt;
        }
        Item<Window<T>> out = std::move(ready_.front());
        ready_.pop_front();
        co_return out;
    }

  private:
    void accept(Event<T> event) {
        const Timestamp start = window_start(event.time, span_);
        if (saturating_add(start, span_) <= watermark_) {
            ++late_;
            return;
        }
        open_[start].push_back(std::move(event.value));
        if (event.time > max_seen_) {
            max_seen_ = event.time;
            advance(saturating_sub(max_seen_, lateness_));
        }
    }

    void advance(Timestamp mark) {
        if (mark <= watermark_) {
            return;
        }
        watermark_ = mark;
        bool closed_any = false;
        while (!open_.empty()) {
            auto first = open_.begin();
            const Timestamp end = saturating_add(first->first, span_);
            if (end > watermark_) {
                break;
            }
            Window<T> window{first->first, end, std::move(first->second), std::exchange(late_, 0)};
            ready_.emplace_back(Event<Window<T>>{first->first, std::move(window)});
            open_.erase(first);
            closed_any = true;
        }
        if (closed_any || watermark_ == Timestamp::max()) {
            ready_.emplace_back(Watermark{watermark_});
        }
    }

    PullerPtr<T> upstream_;
    Duration span_;
    Duration lateness_;
    std::map<Timestamp, std::vector<T>> open_;
    Timestamp watermark_ = Timestamp::min();
    Timestamp max_seen_ = Timestamp::min();
    std::size_t late_ = 0;
    std::deque<Item<Window<T>>> ready_;
    bool finished_ = false;
};

// Terminals are free coroutines that take the description by value, so a
// running pipeline never refers back to the Flow object it came from.

template <class T> Task<std::vector<Event<T>>> collect_events(MakePuller<T> make) {
    PullerPtr<T> puller = make();
    std::vector<Event<T>> out;
    while (std::optional<Item<T>> item = co_await puller->next()) {
        if (auto *event = std::get_if<Event<T>>(&*item)) {
            out.push_back(std::move(*event));
        }
    }
    co_return out;
}

template <class T> Task<std::vector<T>> collect(MakePuller<T> make) {
    PullerPtr<T> puller = make();
    std::vector<T> out;
    while (std::optional<Item<T>> item = co_await puller->next()) {
        if (auto *event = std::get_if<Event<T>>(&*item)) {
            out.push_back(std::move(event->value));
        }
    }
    co_return out;
}

template <class T, class A, class F> Task<A> fold(MakePuller<T> make, A acc, F f) {
    PullerPtr<T> puller = make();
    while (std::optional<Item<T>> item = co_await puller->next()) {
        if (auto *event = std::get_if<Event<T>>(&*item)) {
            acc = co_await call_stage(f, std::move(acc), std::move(event->value));
        }
    }
    co_return acc;
}

template <class T, class F> Task<void> for_each(MakePuller<T> make, F f) {
    PullerPtr<T> puller = make();
    while (std::optional<Item<T>> item = co_await puller->next()) {
        if (auto *event = std::get_if<Event<T>>(&*item)) {
            co_await call_stage(f, std::move(event->value));
        }
    }
}

inline std::size_t default_parallelism(std::size_t requested) {
    if (requested != 0) {
        return requested;
    }
    return std::max<std::size_t>(1, std::thread::hardware_concurrency());
}

} // namespace detail

namespace detail {
/// Stamp each element with its position as its event time.
template <class T> std::vector<Event<T>> by_position(std::vector<T> &&data) {
    std::vector<T> owned = std::move(data);
    std::vector<Event<T>> events;
    events.reserve(owned.size());
    std::int64_t position = 0;
    for (auto &value : owned) {
        events.push_back(Event<T>{Timestamp{Duration{position++}}, std::move(value)});
    }
    return events;
}
} // namespace detail

template <Value T> class Flow {
  public:
    using value_type = T;

    /// A bounded dataset whose time axis is the element position 0..n-1.
    static Flow from(std::vector<T> data)
        requires std::copy_constructible<T>
    {
        return from_events(detail::by_position(std::move(data)));
    }

    /// A bounded dataset whose time axis is `time_of(element)`. Elements are
    /// ordered by that time, so windows behave exactly as on live data.
    template <class TimeOf>
        requires std::copy_constructible<T> && std::is_invocable_r_v<Timestamp, TimeOf &, const T &>
    static Flow from(std::vector<T> data, TimeOf time_of) {
        std::vector<Event<T>> events;
        events.reserve(data.size());
        for (auto &value : data) {
            const Timestamp at = std::invoke(time_of, std::as_const(value));
            events.push_back(Event<T>{at, std::move(value)});
        }
        return from_events(std::move(events));
    }

    /// A bounded dataset of already stamped events.
    static Flow from_events(std::vector<Event<T>> events)
        requires std::copy_constructible<T>
    {
        std::ranges::stable_sort(events, std::ranges::less{}, &Event<T>::time);
        auto shared = std::make_shared<const std::vector<Event<T>>>(std::move(events));
        return Flow([shared]() -> detail::PullerPtr<T> { return std::make_unique<detail::VectorSource<T>>(shared); });
    }

    /// A live stream: each run calls `next()` until it yields std::nullopt and
    /// stamps every value with the wall-clock time it arrived. `next` may be a
    /// plain function or a coroutine returning Task<std::optional<T>>.
    template <class Next>
        requires std::copy_constructible<Next> &&
                 std::is_same_v<typename detail::unwrap_task<std::invoke_result_t<Next &>>::type, std::optional<T>>
    static Flow generate(Next next) {
        return Flow([next = std::move(next)]() -> detail::PullerPtr<T> {
            return std::make_unique<detail::GenerateSource<T, Next>>(next);
        });
    }

    /// Transform each element. `f(T) -> U` or `f(T) -> Task<U>`.
    template <class F>
        requires std::copy_constructible<F> && std::is_invocable_v<F &, T>
    auto map(F f) const {
        using U = typename detail::unwrap_task<std::invoke_result_t<F &, T>>::type;
        static_assert(Value<U>, "weave::Flow::map: the function must return an owning value (not void, "
                                "a pointer, a reference or a view). Use for_each for side effects.");
        return Flow<U>(
            [up = make_, f]() -> detail::PullerPtr<U> { return std::make_unique<detail::MapStage<T, U, F>>(up(), f); });
    }

    /// Transform each element on the thread pool, keeping the input order.
    template <class F>
        requires std::copy_constructible<F> && std::is_invocable_v<F &, T>
    auto map(F f, Parallel parallel) const {
        using U = typename detail::unwrap_task<std::invoke_result_t<F &, T>>::type;
        static_assert(Value<U>, "weave::Flow::map: the function must return an owning value.");
        const std::size_t limit = detail::default_parallelism(parallel.max_in_flight);
        return Flow<U>([up = make_, f, limit]() -> detail::PullerPtr<U> {
            return std::make_unique<detail::ParallelMapStage<T, U, F>>(up(), f, limit);
        });
    }

    /// Keep the elements for which `keep(const T&)` is true.
    template <class P>
        requires std::copy_constructible<P> && std::is_invocable_v<P &, const T &>
    Flow filter(P keep) const {
        return Flow([up = make_, keep]() -> detail::PullerPtr<T> {
            return std::make_unique<detail::FilterStage<T, P>>(up(), keep);
        });
    }

    /// Running state: emits `acc = f(acc, element)` after every element. The
    /// state is passed by value, so there is nothing to share or lock.
    template <class A, class F>
        requires Value<A> && std::copy_constructible<A> && std::copy_constructible<F> && std::is_invocable_v<F &, A, T>
    Flow<A> scan(A initial, F f) const {
        return Flow<A>([up = make_, initial, f]() -> detail::PullerPtr<A> {
            return std::make_unique<detail::ScanStage<T, A, F>>(up(), initial, f);
        });
    }

    /// Tumbling windows of `span` on the event-time axis. Events up to
    /// `lateness` behind the newest one still land in their window.
    Flow<Window<T>> window(Duration span, Duration lateness = Duration::zero()) const {
        if (span <= Duration::zero()) {
            throw std::invalid_argument("weave::Flow::window: span must be positive");
        }
        if (lateness < Duration::zero()) {
            throw std::invalid_argument("weave::Flow::window: lateness must not be negative");
        }
        return Flow<Window<T>>([up = make_, span, lateness]() -> detail::PullerPtr<Window<T>> {
            return std::make_unique<detail::WindowStage<T>>(up(), span, lateness);
        });
    }

    /// Run and gather every value (in event-time order for datasets).
    [[nodiscard]] Task<std::vector<T>> collect() const { return detail::collect<T>(make_); }
    [[nodiscard]] Task<std::vector<Event<T>>> collect_events() const { return detail::collect_events<T>(make_); }

    /// Run and combine every value: `acc = f(acc, element)`.
    template <class A, class F>
        requires Value<A> && std::is_invocable_v<F &, A, T>
    [[nodiscard]] Task<A> fold(A initial, F f) const {
        return detail::fold<T, A, F>(make_, std::move(initial), std::move(f));
    }

    /// Run and observe every value: `f(element)` or a coroutine `f(element) -> Task<void>`.
    template <class F>
        requires std::is_invocable_v<F &, T>
    [[nodiscard]] Task<void> for_each(F f) const {
        return detail::for_each<T, F>(make_, std::move(f));
    }

    /// Run and send every value, with its event time, to an actor.
    template <class Res> [[nodiscard]] Task<void> to(Address<T, Res> sink) const;

  private:
    template <Value> friend class Flow;
    template <Value> friend class Topic;

    explicit Flow(detail::MakePuller<T> make) : make_(std::move(make)) {}

    detail::MakePuller<T> make_;
};

} // namespace weave
