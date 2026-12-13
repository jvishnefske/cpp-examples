// weave::Runtime - owns the threads and the event loop.
//
// The runtime is implemented over Boost.Asio, but no Asio type appears here:
// the implementation lives behind `detail::Executor` (a pimpl handle) in
// src/runtime.cpp. Including this header does not include Boost.
//
// Every piece of work runs on a *strand*: work on one strand never runs
// concurrently with other work on the same strand, and a coroutine always
// resumes on the strand it started on. An actor owns a strand, which is why
// its state needs no locks.
#pragma once

#include "weave/function.hpp"
#include "weave/task.hpp"
#include "weave/value.hpp"

#include <condition_variable>
#include <coroutine>
#include <cstddef>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace weave {

/// Thrown when a message is sent to, or a call is made on, something that has
/// already stopped (an actor whose last Address is gone, a closed channel).
class Stopped : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

class Runtime;

namespace detail {

class StrandImpl;

/// A handle to one strand of a runtime. Copyable; cheap.
class Executor {
  public:
    Executor() noexcept = default;

    void post(Function<void()> work) const;
    void post_after(Duration delay, Function<void()> work) const;
    /// Run work on any pool thread (not on this strand).
    void offload(Function<void()> work) const;
    /// A new, independent strand on the same runtime.
    [[nodiscard]] Executor fork() const;
    /// Hand an exception that nobody awaits to the runtime's error handler.
    void report(const std::exception_ptr &error) const;
    /// Track a root coroutine so Runtime::wait_idle and the destructor wait for it.
    void root_started() const;
    void root_finished() const;

    explicit operator bool() const noexcept { return static_cast<bool>(impl_); }

    /// The strand the calling thread is running on, or an empty executor.
    static Executor current() noexcept;
    static Executor current_or_throw();

  private:
    friend class weave::Runtime;
    friend class StrandImpl;
    explicit Executor(std::shared_ptr<StrandImpl> impl) noexcept : impl_(std::move(impl)) {}
    std::shared_ptr<StrandImpl> impl_;
};

/// Fire-and-forget driver for a root task. Destroys itself when done.
struct Detached {
    struct promise_type {
        Detached get_return_object() noexcept {
            return Detached{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() const noexcept { return {}; }
        std::suspend_never final_suspend() const noexcept { return {}; }
        void return_void() const noexcept {
            // Completion is reported through the driver's callback.
        }
        void unhandled_exception() const noexcept { std::terminate(); }
    };
    std::coroutine_handle<promise_type> handle;
};

inline Detached drive(Task<void> task, Function<void(std::exception_ptr)> done) {
    std::exception_ptr error;
    {
        // Destroy the task's frame (and everything it owns, such as an actor's
        // state) before reporting completion, so wait_idle() returning means
        // that state is gone.
        Task<void> owned = std::move(task);
        try {
            co_await std::move(owned);
        } catch (...) {
            error = std::current_exception();
        }
    }
    done(error);
}

/// Start `task` as a root on `on`. `done` runs on that strand when it finishes.
inline void start_root(const Executor &on, Task<void> task, Function<void(std::exception_ptr)> done) {
    on.root_started();
    Detached driver = drive(std::move(task), [on, done = std::move(done)](std::exception_ptr &&error) mutable {
        done(std::move(error));
        on.root_finished();
    });
    on.post([handle = driver.handle] { handle.resume(); });
}

/// The outcome of an operation completed by a callback.
template <class T> using Outcome = std::variant<std::monostate, T, std::exception_ptr>;

/// Await an operation that reports completion through a callback, resuming on
/// the awaiting coroutine's strand. Used to wrap every Asio operation.
template <class T> class CallbackAwaiter {
  public:
    using Complete = Function<void(Outcome<T>)>;
    explicit CallbackAwaiter(Function<void(Complete)> start) : start_(std::move(start)) {}

    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> awaiting) {
        Executor resume_on = Executor::current_or_throw();
        start_([this, awaiting, resume_on](Outcome<T> outcome) mutable {
            outcome_ = std::move(outcome);
            resume_on.post([awaiting] { awaiting.resume(); });
        });
    }
    T await_resume() {
        if (auto *error = std::get_if<std::exception_ptr>(&outcome_)) {
            std::rethrow_exception(*error);
        }
        return std::move(std::get<T>(outcome_));
    }

  private:
    Function<void(Complete)> start_;
    Outcome<T> outcome_;
};

struct Unit {};

/// One-shot result slot shared between a producer and one awaiting coroutine.
template <class T> class Shared {
  public:
    void set_value(T value) { finish(std::move(value)); }
    void set_error(std::exception_ptr error) { finish(std::move(error)); }

    auto wait() {
        struct Awaiter {
            Shared *self;
            bool await_ready() const noexcept { return false; }
            bool await_suspend(std::coroutine_handle<> awaiting) const {
                Executor on = Executor::current_or_throw();
                std::scoped_lock lock(self->mutex_);
                if (self->outcome_.index() != 0) {
                    return false;
                }
                self->waiter_ = awaiting;
                self->waiter_on_ = std::move(on);
                return true;
            }
            T await_resume() const {
                std::scoped_lock lock(self->mutex_);
                if (auto *error = std::get_if<std::exception_ptr>(&self->outcome_)) {
                    std::rethrow_exception(*error);
                }
                return std::move(std::get<T>(self->outcome_));
            }
        };
        return Awaiter{this};
    }

  private:
    template <class V> void finish(V &&outcome) {
        std::coroutine_handle<> waiter;
        Executor on;
        {
            std::scoped_lock lock(mutex_);
            if (outcome_.index() != 0) {
                return;
            }
            outcome_ = std::forward<V>(outcome);
            waiter = std::exchange(waiter_, {});
            on = std::move(waiter_on_);
        }
        if (waiter) {
            on.post([waiter] { waiter.resume(); });
        }
    }

    std::mutex mutex_;
    Outcome<T> outcome_;
    std::coroutine_handle<> waiter_;
    Executor waiter_on_;
};

/// Start `task` on its own strand and return a slot that completes with it.
template <class T> std::shared_ptr<Shared<T>> start_child(const Executor &parent, Task<T> task) {
    auto slot = std::make_shared<Shared<T>>();
    auto body = [](Task<T> inner, std::shared_ptr<Shared<T>> out) -> Task<void> {
        out->set_value(co_await std::move(inner));
    };
    start_root(parent.fork(), body(std::move(task), slot), [slot](const std::exception_ptr &error) {
        if (error) {
            slot->set_error(error);
        }
    });
    return slot;
}

template <class T> struct BlockState {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    std::optional<T> value;
    std::exception_ptr error;
};

template <class T> using lift_void_t = std::conditional_t<std::is_void_v<T>, Unit, T>;

} // namespace detail

/// Options for a Runtime.
struct RuntimeOptions {
    /// Worker threads; 0 means one per hardware thread.
    std::size_t threads = 0;
    /// Receives exceptions that escape tasks nobody awaits (spawned tasks,
    /// actor handlers invoked with send). Default: print to stderr.
    Function<void(std::exception_ptr)> on_error{};
};

class Runtime {
  public:
    Runtime();
    explicit Runtime(RuntimeOptions options);
    /// Waits until every spawned task and actor has finished, then joins.
    ~Runtime();
    Runtime(const Runtime &) = delete;
    Runtime &operator=(const Runtime &) = delete;
    Runtime(Runtime &&) = delete;
    Runtime &operator=(Runtime &&) = delete;

    /// Run a task in the background on its own strand.
    void spawn(Task<void> task) const;

    /// Run a task and wait for its result on the calling thread. Must not be
    /// called from inside the runtime.
    template <class T> T block_on(Task<T> task) const {
        using Stored = detail::lift_void_t<T>;
        auto state = std::make_shared<detail::BlockState<Stored>>();
        auto body = [](Task<T> inner, std::shared_ptr<detail::BlockState<Stored>> out) -> Task<void> {
            if constexpr (std::is_void_v<T>) {
                co_await std::move(inner);
                out->value.emplace();
            } else {
                out->value.emplace(co_await std::move(inner));
            }
        };
        run_blocking(body(std::move(task), state), [state](std::exception_ptr error) {
            std::scoped_lock lock(state->mutex);
            state->error = std::move(error);
            state->done = true;
            state->cv.notify_all();
        });
        std::unique_lock lock(state->mutex);
        state->cv.wait(lock, [&state] { return state->done; });
        if (state->error) {
            std::rethrow_exception(state->error);
        }
        if constexpr (!std::is_void_v<T>) {
            std::optional<T> &value = state->value;
            if (!value.has_value()) {
                throw std::logic_error("weave: task finished without a result");
            }
            return std::move(*value);
        }
    }

    /// Block until no spawned task or actor is running.
    void wait_idle() const;

    [[nodiscard]] std::size_t thread_count() const noexcept;

    /// The runtime's root strand. Used by spawn(); not needed in user code.
    [[nodiscard]] const detail::Executor &executor() const noexcept { return root_; }

  private:
    void run_blocking(Task<void> task, Function<void(std::exception_ptr)> done) const;
    detail::Executor root_;
};

/// Suspend the calling coroutine for `delay`.
inline detail::CallbackAwaiter<detail::Unit> sleep_for(Duration delay) {
    return detail::CallbackAwaiter<detail::Unit>([delay](detail::CallbackAwaiter<detail::Unit>::Complete done) {
        detail::Executor::current_or_throw().post_after(delay,
                                                        [done = std::move(done)]() mutable { done(detail::Unit{}); });
    });
}

/// Let other work on this strand run before continuing.
inline detail::CallbackAwaiter<detail::Unit> yield() {
    return detail::CallbackAwaiter<detail::Unit>([](detail::CallbackAwaiter<detail::Unit>::Complete done) {
        detail::Executor::current_or_throw().post([done = std::move(done)]() mutable { done(detail::Unit{}); });
    });
}

/// Run a blocking or CPU-heavy function on the thread pool and resume on the
/// calling strand with its result. `fn` is taken by value: it owns what it uses.
template <class F>
    requires std::is_invocable_v<F &>
auto offload(F fn) -> Task<std::invoke_result_t<F &>> {
    using R = std::invoke_result_t<F &>;
    using Stored = detail::lift_void_t<R>;
    detail::CallbackAwaiter<Stored> awaiter(
        [work = std::move(fn)](typename detail::CallbackAwaiter<Stored>::Complete done) mutable {
            detail::Executor::current_or_throw().offload([work = std::move(work), done = std::move(done)]() mutable {
                try {
                    if constexpr (std::is_void_v<R>) {
                        work();
                        done(detail::Unit{});
                    } else {
                        done(work());
                    }
                } catch (...) {
                    done(std::current_exception());
                }
            });
        });
    if constexpr (std::is_void_v<R>) {
        co_await awaiter;
    } else {
        co_return co_await awaiter;
    }
}

/// A task that is already running; `co_await std::move(started)` waits for its
/// result (or rethrows its exception). Made by weave::start.
template <class T> class Started {
    using Stored = detail::lift_void_t<T>;

  public:
    explicit Started(std::shared_ptr<detail::Shared<Stored>> slot) noexcept : slot_(std::move(slot)) {}

    auto operator co_await() && {
        struct Awaiter {
            std::shared_ptr<detail::Shared<Stored>> slot;
            decltype(std::declval<detail::Shared<Stored> &>().wait()) inner;
            bool await_ready() const noexcept { return inner.await_ready(); }
            bool await_suspend(std::coroutine_handle<> awaiting) const { return inner.await_suspend(awaiting); }
            T await_resume() const {
                if constexpr (std::is_void_v<T>) {
                    (void)inner.await_resume();
                } else {
                    return inner.await_resume();
                }
            }
        };
        auto *raw = slot_.get();
        return Awaiter{std::move(slot_), raw->wait()};
    }

  private:
    std::shared_ptr<detail::Shared<Stored>> slot_;
};

/// Start `task` now, on its own strand, and keep going. Await the result later
/// with `co_await std::move(started)`. Must be called inside the runtime.
template <class T> Started<T> start(Task<T> task) {
    const detail::Executor here = detail::Executor::current_or_throw();
    if constexpr (std::is_void_v<T>) {
        auto unit = [](Task<void> inner) -> Task<detail::Unit> {
            co_await std::move(inner);
            co_return detail::Unit{};
        };
        return Started<T>(detail::start_child(here, unit(std::move(task))));
    } else {
        return Started<T>(detail::start_child(here, std::move(task)));
    }
}

/// Run every task concurrently, each on its own strand, and wait for all of
/// them. Results keep the order of the input; the first exception is rethrown
/// after every task has finished.
template <class T> Task<std::vector<T>> when_all(std::vector<Task<T>> tasks) {
    const detail::Executor here = detail::Executor::current_or_throw();
    std::vector<std::shared_ptr<detail::Shared<T>>> slots;
    slots.reserve(tasks.size());
    for (auto &task : tasks) {
        slots.push_back(detail::start_child(here, std::move(task)));
    }
    std::vector<T> results;
    results.reserve(slots.size());
    std::exception_ptr first_error;
    for (auto &slot : slots) {
        try {
            results.push_back(co_await slot->wait());
        } catch (...) {
            if (!first_error) {
                first_error = std::current_exception();
            }
        }
    }
    if (first_error) {
        std::rethrow_exception(first_error);
    }
    co_return results;
}

inline Task<void> when_all(std::vector<Task<void>> tasks) {
    std::vector<Task<detail::Unit>> units;
    units.reserve(tasks.size());
    for (auto &task : tasks) {
        units.push_back([](Task<void> inner) -> Task<detail::Unit> {
            co_await std::move(inner);
            co_return detail::Unit{};
        }(std::move(task)));
    }
    co_await when_all(std::move(units));
}

} // namespace weave
