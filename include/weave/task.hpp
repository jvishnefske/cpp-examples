// weave::Task<T> - the one coroutine type of the framework.
//
// A Task is lazy (nothing runs until it is awaited or handed to a Runtime),
// owns its coroutine frame (destroying the Task destroys the frame) and can be
// awaited exactly once. Exceptions thrown inside propagate to the awaiter.
#pragma once

#include "weave/value.hpp"

#include <atomic>
#include <coroutine>
#include <exception>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace weave {

template <class T = void> class Task;

namespace detail {

struct PromiseBase {
    std::coroutine_handle<> continuation{};
    std::exception_ptr error{};
    /// Set by the awaiter once it has started the task, and by the task when
    /// it finishes. Whichever sets it second resumes the awaiter. This keeps a loop of tasks that finish at once from
    /// growing the stack, without relying on the compiler turning symmetric transfer into a tail call (GCC does not
    /// below -O2 or under AddressSanitizer).
    std::atomic<bool> handoff{false};

    std::suspend_always initial_suspend() const noexcept { return {}; }

    struct FinalAwaiter {
        bool await_ready() const noexcept { return false; }
        template <class P> std::coroutine_handle<> await_suspend(std::coroutine_handle<P> done) const noexcept {
            PromiseBase &promise = done.promise();
            if (promise.handoff.exchange(true, std::memory_order_acq_rel)) {
                // The awaiter is already suspended: resume it.
                return promise.continuation;
            }
            // Finished while the awaiter is still inside await_suspend; it
            // will see the flag and carry on without suspending.
            return std::noop_coroutine();
        }
        void await_resume() const noexcept {
            // Never resumed: a finished frame is only destroyed.
        }
    };

    FinalAwaiter final_suspend() const noexcept { return {}; }
    void unhandled_exception() noexcept { error = std::current_exception(); }

    void rethrow_if_failed() const {
        if (error) {
            std::rethrow_exception(error);
        }
    }
};

template <class T> struct Promise : PromiseBase {
    std::optional<T> value;

    Task<T> get_return_object() noexcept;

    template <class U>
        requires std::convertible_to<U &&, T>
    void return_value(U &&result) {
        value.emplace(std::forward<U>(result));
    }

    T take() {
        rethrow_if_failed();
        if (!value.has_value()) {
            throw std::logic_error("weave: task finished without a result");
        }
        return std::move(*value);
    }
};

template <> struct Promise<void> : PromiseBase {
    Task<void> get_return_object() noexcept;
    void return_void() const noexcept {
        // Nothing to store.
    }
    void take() const { rethrow_if_failed(); }
};

template <class T> struct is_task : std::false_type {};
template <class T> struct is_task<Task<T>> : std::true_type {
    using value_type = T;
};

} // namespace detail

template <class T> inline constexpr bool is_task_v = detail::is_task<std::remove_cvref_t<T>>::value;

template <class T> class [[nodiscard]] Task {
    static_assert(std::is_void_v<T> || Value<T>,
                  "weave::Task<T>: T must own its data (no pointers, references, string_view or span). "
                  "Return std::string instead of std::string_view, a value instead of a reference.");

  public:
    using promise_type = detail::Promise<T>;
    using value_type = T;
    using Handle = std::coroutine_handle<promise_type>;

    Task(Task &&other) noexcept : handle_(std::exchange(other.handle_, {})) {}
    Task &operator=(Task &&other) noexcept {
        if (this != &other) {
            destroy();
            handle_ = std::exchange(other.handle_, {});
        }
        return *this;
    }
    Task(const Task &) = delete;
    Task &operator=(const Task &) = delete;
    ~Task() { destroy(); }

    [[nodiscard]] bool valid() const noexcept { return static_cast<bool>(handle_); }

    /// Await the task. Only an rvalue can be awaited: `co_await make_task()` or
    /// `co_await std::move(task)`, so a task cannot be awaited twice.
    auto operator co_await() && noexcept {
        struct Awaiter {
            Handle handle;
            bool await_ready() const noexcept { return !handle || handle.done(); }
            bool await_suspend(std::coroutine_handle<> awaiting) const {
                handle.promise().continuation = awaiting;
                handle.resume();
                // True: still running, the task resumes us when it finishes.
                // False: it already finished, so continue right away.
                return !handle.promise().handoff.exchange(true, std::memory_order_acq_rel);
            }
            T await_resume() const {
                if (!handle) {
                    throw std::logic_error("weave: awaited an empty Task");
                }
                return handle.promise().take();
            }
        };
        return Awaiter{handle_};
    }

  private:
    friend promise_type;
    explicit Task(Handle handle) noexcept : handle_(handle) {}

    void destroy() noexcept {
        if (handle_) {
            std::exchange(handle_, {}).destroy();
        }
    }

    Handle handle_;
};

namespace detail {
template <class T> Task<T> Promise<T>::get_return_object() noexcept {
    return Task<T>{std::coroutine_handle<Promise<T>>::from_promise(*this)};
}
inline Task<void> Promise<void>::get_return_object() noexcept {
    return Task<void>{std::coroutine_handle<Promise<void>>::from_promise(*this)};
}
} // namespace detail

} // namespace weave
