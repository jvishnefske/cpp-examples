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
    Function(F &&callable) { // implicit, like std::function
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

    explicit operator bool() const noexcept { return ops_ != nullptr; }

    /// Call the target. Arguments are forwarded straight through, so a
    /// by-value parameter is constructed once, in the target.
    template <class... A>
        requires(sizeof...(A) == sizeof...(Args) && (std::is_convertible_v<A &&, Args> && ...))
    R operator()(A &&...args) {
        if (ops_ == nullptr) {
            throw std::bad_function_call();
        }
        return ops_->invoke(storage_.data(), static_cast<Args>(std::forward<A>(args))...);
    }

  private:
    static constexpr std::size_t inline_size = 4 * sizeof(void *);

    struct Ops {
        R (*invoke)(std::byte *, Args &&...);
        void (*relocate)(std::byte *dst, std::byte *src) noexcept;
        void (*destroy)(std::byte *) noexcept;
    };

    template <class F>
    static constexpr bool stored_inline =
        sizeof(F) <= inline_size && alignof(F) <= alignof(std::max_align_t) && std::is_nothrow_move_constructible_v<F>;

    template <class F> static R call(F &callable, Args &&...args) {
        if constexpr (std::is_void_v<R>) {
            std::invoke(callable, std::forward<Args>(args)...);
        } else {
            return std::invoke(callable, std::forward<Args>(args)...);
        }
    }

    template <class F> struct Inline {
        static F &get(std::byte *p) noexcept { return *std::launder(reinterpret_cast<F *>(p)); }
        static R invoke(std::byte *p, Args &&...args) { return call(get(p), std::forward<Args>(args)...); }
        static void relocate(std::byte *dst, std::byte *src) noexcept {
            ::new (static_cast<void *>(dst)) F(std::move(get(src)));
            get(src).~F();
        }
        static void destroy(std::byte *p) noexcept { get(p).~F(); }
        static constexpr Ops ops{&invoke, &relocate, &destroy};
    };

    template <class F> struct Heap {
        static F *&get(std::byte *p) noexcept { return *std::launder(reinterpret_cast<F **>(p)); }
        static R invoke(std::byte *p, Args &&...args) { return call(*get(p), std::forward<Args>(args)...); }
        static void relocate(std::byte *dst, std::byte *src) noexcept {
            ::new (static_cast<void *>(dst)) F *(get(src));
        }
        static void destroy(std::byte *p) noexcept { std::unique_ptr<F> owned(get(p)); }
        static constexpr Ops ops{&invoke, &relocate, &destroy};
    };

    template <class F, class Arg> void emplace(Arg &&arg) {
        if constexpr (stored_inline<F>) {
            ::new (static_cast<void *>(storage_.data())) F(std::forward<Arg>(arg));
            ops_ = &Inline<F>::ops;
        } else {
            auto owned = std::make_unique<F>(std::forward<Arg>(arg));
            ::new (static_cast<void *>(storage_.data())) F *(owned.release());
            ops_ = &Heap<F>::ops;
        }
    }

    void take(Function &other) noexcept {
        if (other.ops_ != nullptr) {
            other.ops_->relocate(storage_.data(), other.storage_.data());
            ops_ = std::exchange(other.ops_, nullptr);
        }
    }

    void reset() noexcept {
        if (ops_ != nullptr) {
            std::exchange(ops_, nullptr)->destroy(storage_.data());
        }
    }

    alignas(std::max_align_t) std::array<std::byte, inline_size> storage_{};
    const Ops *ops_ = nullptr;
};

} // namespace weave
