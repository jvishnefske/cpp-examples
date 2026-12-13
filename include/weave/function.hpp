// weave::Function - the std::function-style vocabulary type of the framework.
//
// A move-only, type-erased callable with a small inline buffer. Every callback
// the framework stores (actor handlers, flow stages, completion callbacks) is
// held in one of these, so user code never needs to name a closure type and the
// framework's implementation files never need to see user types.
#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace weave {

template <class Signature> class Function;

template <class R, class... Args> class Function<R(Args...)> {
  public:
    Function() noexcept = default;

    template <class F>
        requires(!std::is_same_v<std::remove_cvref_t<F>, Function> &&
                 std::is_invocable_r_v<R, std::decay_t<F> &, Args...> && std::is_constructible_v<std::decay_t<F>, F>)
    explicit(false) Function(F &&callable) { // implicit on purpose, like std::function
        emplace<std::decay_t<F>>(std::forward<F>(callable));
    }

    Function(Function &&other) noexcept { take(other); }

    Function &operator=(Function &&other) noexcept {
        if (this != &other) {
            reset();
            take(other);
        }
        return *this;
    }

    Function(const Function &) = delete;
    Function &operator=(const Function &) = delete;

    ~Function() { reset(); }

    explicit operator bool() const noexcept { return target_ != nullptr; }

    /// Call the target. Arguments are forwarded straight through, so a
    /// by-value parameter is constructed once, in the target.
    template <class... A>
        requires(sizeof...(A) == sizeof...(Args) && (std::is_convertible_v<A &&, Args> && ...))
    R operator()(A &&...args) {
        if (target_ == nullptr) {
            throw std::bad_function_call();
        }
        return target_->invoke(static_cast<Args>(std::forward<A>(args))...);
    }

  private:
    /// The stored callable, seen through its type-erased interface.
    class Target {
      public:
        Target() = default;
        Target(const Target &) = delete;
        Target &operator=(const Target &) = delete;
        Target(Target &&) = delete;
        Target &operator=(Target &&) = delete;

        virtual R invoke(Args &&...args) = 0;
        /// Move into `buffer` (or keep living on the heap); returns where it is now.
        virtual Target *relocate(std::byte *buffer) noexcept = 0;
        virtual void destroy() noexcept = 0;

      protected:
        ~Target() = default;
    };

    template <class F> static R call(F &callable, Args &&...args) {
        if constexpr (std::is_void_v<R>) {
            std::invoke(callable, static_cast<Args &&>(args)...);
        } else {
            return std::invoke(callable, static_cast<Args &&>(args)...);
        }
    }

    /// A callable stored in the inline buffer.
    template <class F> class Local final : public Target {
      public:
        template <class A>
            requires std::is_constructible_v<F, A>
        explicit Local(A &&callable) : callable_(std::forward<A>(callable)) {}
        R invoke(Args &&...args) override { return call(callable_, static_cast<Args &&>(args)...); }
        Target *relocate(std::byte *buffer) noexcept override {
            Local &moved = *::new (static_cast<void *>(buffer)) Local(std::move(callable_));
            std::destroy_at(this);
            return &moved;
        }
        void destroy() noexcept override { std::destroy_at(this); }

      private:
        F callable_;
    };

    /// A callable too big (or too throwing to move) for the buffer.
    template <class F> class Remote final : public Target {
      public:
        template <class A>
            requires std::is_constructible_v<F, A>
        explicit Remote(A &&callable) : callable_(std::forward<A>(callable)) {}
        R invoke(Args &&...args) override { return call(callable_, static_cast<Args &&>(args)...); }
        Target *relocate(std::byte * /*buffer*/) noexcept override { return this; }
        void destroy() noexcept override { const std::unique_ptr<Remote> owned(this); }

      private:
        F callable_;
    };

    static constexpr std::size_t inline_size = 5 * sizeof(void *);

    template <class F>
    static constexpr bool stored_inline =
        sizeof(Local<F>) <= inline_size && alignof(Local<F>) <= alignof(std::max_align_t) &&
        std::is_nothrow_move_constructible_v<F>;

    template <class F, class A> void emplace(A &&callable) {
        if constexpr (stored_inline<F>) {
            Local<F> &local = *::new (static_cast<void *>(storage_.data())) Local<F>(std::forward<A>(callable));
            target_ = &local;
        } else {
            target_ = std::make_unique<Remote<F>>(std::forward<A>(callable)).release();
        }
    }

    void take(Function &other) noexcept {
        if (other.target_ != nullptr) {
            target_ = std::exchange(other.target_, nullptr)->relocate(storage_.data());
        }
    }

    void reset() noexcept {
        if (target_ != nullptr) {
            std::exchange(target_, nullptr)->destroy();
        }
    }

    alignas(std::max_align_t) std::array<std::byte, inline_size> storage_{};
    Target *target_ = nullptr;
};

} // namespace weave
