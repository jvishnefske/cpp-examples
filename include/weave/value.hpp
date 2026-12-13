// weave::Value - the rule that keeps coroutine business logic memory safe.
//
// Everything that crosses a suspension point through the framework (messages,
// flow elements, task results, replies) must own its data. A raw pointer, a
// reference, a std::string_view or a std::span would dangle as soon as the
// caller's frame moves on while the coroutine is suspended, so the framework
// rejects them at compile time with a readable message.
#pragma once

#include <chrono>
#include <concepts>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <type_traits>

namespace weave {

/// Specialise to `std::true_type` for your own view types (types that point at
/// data they do not own) so that weave refuses to carry them across a suspension.
template <class T> struct is_non_owning : std::false_type {};
template <class C, class Tr> struct is_non_owning<std::basic_string_view<C, Tr>> : std::true_type {};
template <class T, std::size_t Extent> struct is_non_owning<std::span<T, Extent>> : std::true_type {};
template <class T> struct is_non_owning<std::reference_wrapper<T>> : std::true_type {};

/// A type that owns its data and can be moved into a coroutine frame.
template <class T>
concept Value = std::is_object_v<T> && !std::is_array_v<T> && !std::is_pointer_v<T> && !std::is_member_pointer_v<T> &&
                !std::is_const_v<T> && !is_non_owning<T>::value && std::move_constructible<T> && std::destructible<T>;

/// Event-time axis. For live data it is wall-clock time; for a dataset built
/// from a plain vector it is the element position (see Flow::from).
using Duration = std::chrono::nanoseconds;
using Timestamp = std::chrono::sys_time<Duration>;

/// The span that covers `count` positions of a positional dataset.
constexpr Duration elements(std::int64_t count) noexcept { return Duration{count}; }

/// One element of a stream: a value and the moment (or position) it describes.
template <Value T> struct Event {
    Timestamp time{};
    T value;
};

/// A promise from a source that no event earlier than `time` will follow.
struct Watermark {
    Timestamp time{};
};

/// Wall-clock now on the event-time axis.
inline Timestamp now() noexcept { return std::chrono::time_point_cast<Duration>(std::chrono::system_clock::now()); }

} // namespace weave
