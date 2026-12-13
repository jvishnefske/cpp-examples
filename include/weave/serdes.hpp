// weave serialization: describe a struct once, get a compact binary codec and a
// readable text codec for it.
//
//   struct Reading { std::string sensor; double value{}; std::int64_t seq{}; };
//   constexpr auto weave_fields(weave::Type<Reading>) {
//       return weave::fields(weave::field("sensor", &Reading::sensor),
//                            weave::field("value", &Reading::value),
//                            weave::field("seq", &Reading::seq));
//   }
//   std::vector<std::byte> bytes = weave::encode(reading);
//   weave::Result<Reading> back = weave::decode<Reading>(bytes);
//   std::string text = weave::to_text(reading);   // {sensor="a",value=1.5,seq=3}
//
// Decoding never trusts its input: it never throws on malformed data, never
// reads out of bounds and never allocates more than the input can justify. A
// bad message gives a Result holding a DecodeError with the byte offset.
//
// Supported field types: bool, integers, float, double, enums, std::string,
// std::vector, std::optional, std::variant and other described structs.
#pragma once

#include "weave/value.hpp"

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace weave {

/// Tag used to find a type's description by argument-dependent lookup.
template <class T> struct Type {};

template <class C, class M> struct Field {
    std::string_view name;
    M C::*member;
};

template <class C, class M> constexpr Field<C, M> field(std::string_view name, M C::*member) noexcept {
    return Field<C, M>{name, member};
}

template <class... Fs> constexpr std::tuple<Fs...> fields(Fs... f) noexcept { return std::tuple<Fs...>{f...}; }

/// A struct with a `weave_fields(weave::Type<T>)` description in its namespace.
template <class T>
concept Described = std::is_class_v<T> && requires { weave_fields(Type<T>{}); };

struct DecodeError {
    std::string message;
    std::size_t offset = 0;
};

/// Thrown by Result::value() when there is no value.
class DecodeFailed : public std::runtime_error {
  public:
    explicit DecodeFailed(const DecodeError &error)
        : std::runtime_error(std::format("weave: decode failed at offset {}: {}", error.offset, error.message)),
          offset_(error.offset) {}
    /// Where in the input decoding stopped.
    [[nodiscard]] std::size_t offset() const noexcept { return offset_; }

  private:
    std::size_t offset_;
};

/// The value or the reason it could not be decoded.
template <Value T> class Result {
  public:
    explicit Result(T value) : storage_(std::in_place_index<0>, std::move(value)) {}
    explicit Result(DecodeError error) : storage_(std::in_place_index<1>, std::move(error)) {}

    [[nodiscard]] bool ok() const noexcept { return storage_.index() == 0; }
    explicit operator bool() const noexcept { return ok(); }

    /// The value; throws DecodeFailed (a std::runtime_error) otherwise.
    T &value() & {
        check();
        return std::get<0>(storage_);
    }
    const T &value() const & {
        check();
        return std::get<0>(storage_);
    }
    T value() && {
        check();
        return std::move(std::get<0>(storage_));
    }
    [[nodiscard]] const DecodeError &error() const { return std::get<1>(storage_); }

  private:
    void check() const {
        if (!ok()) {
            throw DecodeFailed(std::get<1>(storage_));
        }
    }
    std::variant<T, DecodeError> storage_;
};

/// Upper bounds applied while decoding untrusted input.
struct DecodeLimits {
    /// Most elements accepted in one vector.
    std::size_t max_elements = std::size_t{1} << 20;
    /// Deepest nesting of structs, vectors, optionals and variants.
    std::size_t max_depth = 64;
};

namespace detail {

// Byte-level primitives, implemented in src/serdes.cpp.

class BinaryWriter {
  public:
    explicit BinaryWriter(std::vector<std::byte> &out) noexcept : out_(&out) {}
    void varint(std::uint64_t v);
    void fixed32(std::uint32_t v);
    void fixed64(std::uint64_t v);
    void raw(std::span<const std::byte> bytes);

  private:
    std::vector<std::byte> *out_;
};

class BinaryReader {
  public:
    BinaryReader(std::span<const std::byte> in, DecodeLimits limits) noexcept : in_(in), limits_(limits) {}
    bool varint(std::uint64_t &v);
    bool fixed32(std::uint32_t &v);
    bool fixed64(std::uint64_t &v);
    bool string(std::string &s);
    /// An element count that the remaining input can plausibly hold.
    bool count(std::size_t &n, std::size_t min_element_size);
    bool fail(std::string_view message);
    bool enter();
    void leave() noexcept { --depth_; }
    [[nodiscard]] bool at_end() const noexcept { return pos_ == in_.size(); }
    [[nodiscard]] DecodeError take_error() { return std::move(error_); }

  private:
    std::span<const std::byte> in_;
    DecodeLimits limits_;
    std::size_t pos_ = 0;
    std::size_t depth_ = 0;
    bool failed_ = false;
    DecodeError error_;
};

class TextWriter {
  public:
    explicit TextWriter(std::string &out) noexcept : out_(&out) {}
    void raw(std::string_view s);
    void string(std::string_view s);
    void integer(std::int64_t v);
    void uinteger(std::uint64_t v);
    void real(double v);

  private:
    std::string *out_;
};

class TextReader {
  public:
    TextReader(std::string_view in, DecodeLimits limits) noexcept : in_(in), limits_(limits) {}
    bool expect(char c);
    /// Consume `c` if it is next (after whitespace).
    bool accept(char c);
    bool keyword(std::string_view word);
    bool string(std::string &s);
    bool integer(std::int64_t &v);
    bool uinteger(std::uint64_t &v);
    bool real(double &v);
    bool name(std::string_view expected);
    bool element_allowed(std::size_t count);
    bool fail(std::string_view message);
    bool enter();
    void leave() noexcept { --depth_; }
    [[nodiscard]] bool at_end();
    [[nodiscard]] DecodeError take_error() { return std::move(error_); }

  private:
    void skip_space() noexcept;
    /// The escape sequence at the cursor (backslash included).
    bool escape(std::string &s);
    /// The four hex digits of a \u escape, at the cursor.
    bool hex_escape(std::string &s);
    std::string_view in_;
    DecodeLimits limits_;
    std::size_t pos_ = 0;
    std::size_t depth_ = 0;
    bool failed_ = false;
    DecodeError error_;
};

template <class T> struct is_vector : std::false_type {};
template <class E, class A> struct is_vector<std::vector<E, A>> : std::true_type {};
template <class T> struct is_optional : std::false_type {};
template <class E> struct is_optional<std::optional<E>> : std::true_type {};
template <class T> struct is_variant : std::false_type {};
template <class... E> struct is_variant<std::variant<E...>> : std::true_type {};

template <class T> constexpr bool unsupported = false;

template <class T> constexpr bool fits(std::uint64_t v) noexcept {
    if constexpr (sizeof(T) < sizeof(std::uint64_t)) {
        return v <= std::uint64_t{std::numeric_limits<T>::max()};
    } else {
        return true;
    }
}

template <class T> constexpr bool fits(std::int64_t v) noexcept {
    if constexpr (sizeof(T) < sizeof(std::int64_t)) {
        return v >= std::int64_t{std::numeric_limits<T>::min()} && v <= std::int64_t{std::numeric_limits<T>::max()};
    } else {
        return true;
    }
}

/// Counts one level of nesting for as long as it lives.
template <class Reader> class Nested {
  public:
    explicit Nested(Reader &reader) : reader_(&reader), entered_(reader.enter()) {}
    Nested(const Nested &) = delete;
    Nested &operator=(const Nested &) = delete;
    Nested(Nested &&) = delete;
    Nested &operator=(Nested &&) = delete;
    ~Nested() {
        if (entered_) {
            reader_->leave();
        }
    }
    [[nodiscard]] bool entered() const noexcept { return entered_; }

  private:
    Reader *reader_;
    bool entered_;
};

template <class T> constexpr void require_scoped_enum() {
    static_assert(std::is_enum_v<T> && !std::is_convertible_v<T, std::underlying_type_t<T>>,
                  "weave serdes: use a scoped enum (enum class) so every value is valid");
}

/// Fewest bytes one encoded T can take; used to reject impossible counts.
template <class T> constexpr std::size_t min_size() {
    if constexpr (std::is_same_v<T, float>) {
        return 4;
    } else if constexpr (std::is_same_v<T, double>) {
        return 8;
    } else if constexpr (Described<T>) {
        return std::apply(
            [](auto... f) {
                return (std::size_t{0} + ... +
                        min_size<std::remove_cvref_t<decltype(std::declval<T &>().*(f.member))>>());
            },
            weave_fields(Type<T>{}));
    } else {
        return 1;
    }
}

/// The bits a float is encoded as. Every NaN is written as the quiet NaN of
/// its sign, so a value has exactly one encoding and survives the text format.
template <class F> auto encoded_bits(F v) noexcept {
    using Bits = std::conditional_t<sizeof(F) == 4, std::uint32_t, std::uint64_t>;
    if (std::isnan(v)) {
        const F quiet = std::numeric_limits<F>::quiet_NaN();
        return std::bit_cast<Bits>(std::signbit(v) ? -quiet : quiet);
    }
    return std::bit_cast<Bits>(v);
}

/// Decode float bits, rejecting NaNs that are not in the form encode writes.
template <class F, class Bits> bool decode_bits(BinaryReader &r, Bits raw, F &out) {
    const auto value = std::bit_cast<F>(raw);
    if (std::isnan(value) && encoded_bits(value) != raw) {
        return r.fail("NaN must be a plain quiet NaN");
    }
    out = value;
    return true;
}

template <class T> void write_binary(BinaryWriter &w, const T &v) {
    if constexpr (std::is_same_v<T, bool>) {
        w.varint(v ? 1U : 0U);
    } else if constexpr (std::is_enum_v<T>) {
        require_scoped_enum<T>();
        write_binary(w, static_cast<std::underlying_type_t<T>>(v));
    } else if constexpr (std::is_integral_v<T> && std::is_unsigned_v<T>) {
        w.varint(static_cast<std::uint64_t>(v));
    } else if constexpr (std::is_integral_v<T>) {
        const auto wide = static_cast<std::int64_t>(v);
        w.varint((static_cast<std::uint64_t>(wide) << 1U) ^ static_cast<std::uint64_t>(wide >> 63));
    } else if constexpr (std::is_same_v<T, float>) {
        w.fixed32(encoded_bits(v));
    } else if constexpr (std::is_same_v<T, double>) {
        w.fixed64(encoded_bits(v));
    } else if constexpr (std::is_same_v<T, std::string>) {
        w.varint(v.size());
        w.raw(std::as_bytes(std::span(v.data(), v.size())));
    } else if constexpr (is_vector<T>::value) {
        w.varint(v.size());
        for (const auto &e : v) {
            write_binary(w, e);
        }
    } else if constexpr (is_optional<T>::value) {
        w.varint(v.has_value() ? 1U : 0U);
        if (v) {
            write_binary(w, *v);
        }
    } else if constexpr (is_variant<T>::value) {
        w.varint(v.index());
        std::visit([&w](const auto &alt) { write_binary(w, alt); }, v);
    } else if constexpr (Described<T>) {
        std::apply([&w, &v](const auto &...f) { (write_binary(w, v.*(f.member)), ...); }, weave_fields(Type<T>{}));
    } else {
        static_assert(unsupported<T>, "weave::encode: unsupported field type");
    }
}

template <class T> bool read_integer(BinaryReader &r, T &out) {
    std::uint64_t raw = 0;
    if (!r.varint(raw)) {
        return false;
    }
    if constexpr (std::is_unsigned_v<T>) {
        if (!fits<T>(raw)) {
            return r.fail("integer out of range");
        }
        out = static_cast<T>(raw);
    } else {
        const auto value = static_cast<std::int64_t>(raw >> 1U) ^ -static_cast<std::int64_t>(raw & 1U);
        if (!fits<T>(value)) {
            return r.fail("integer out of range");
        }
        out = static_cast<T>(value);
    }
    return true;
}

/// Run `body` one nesting level deeper, failing if the input nests too deep.
template <class Reader, class Body> bool nested(Reader &r, Body body) {
    const Nested guard(r);
    return guard.entered() && body();
}

// ---- binary decoding ---------------------------------------------------------

template <class T> bool read_binary(BinaryReader &r, T &out);

inline bool read_bool_binary(BinaryReader &r, bool &out) {
    std::uint64_t raw = 0;
    if (!r.varint(raw)) {
        return false;
    }
    if (raw > 1) {
        return r.fail("bool must be 0 or 1");
    }
    out = raw == 1;
    return true;
}

template <class T> bool read_enum_binary(BinaryReader &r, T &out) {
    require_scoped_enum<T>();
    std::underlying_type_t<T> raw{};
    if (!read_integer(r, raw)) {
        return false;
    }
    out = static_cast<T>(raw);
    return true;
}

template <class F> bool read_float_binary(BinaryReader &r, F &out) {
    if constexpr (sizeof(F) == sizeof(std::uint32_t)) {
        std::uint32_t raw = 0;
        return r.fixed32(raw) && decode_bits(r, raw, out);
    } else {
        std::uint64_t raw = 0;
        return r.fixed64(raw) && decode_bits(r, raw, out);
    }
}

template <class E> bool read_elements_binary(BinaryReader &r, std::vector<E> &out) {
    std::size_t n = 0;
    if (!r.count(n, min_size<E>())) {
        return false;
    }
    out.clear();
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        E element{};
        if (!read_binary(r, element)) {
            return false;
        }
        out.push_back(std::move(element));
    }
    return true;
}

template <class E> bool read_optional_binary(BinaryReader &r, std::optional<E> &out) {
    std::uint64_t flag = 0;
    if (!r.varint(flag)) {
        return false;
    }
    if (flag > 1) {
        return r.fail("optional flag must be 0 or 1");
    }
    if (flag == 0) {
        out.reset();
        return true;
    }
    E inner{};
    if (!read_binary(r, inner)) {
        return false;
    }
    out = std::move(inner);
    return true;
}

template <class V, std::size_t I = 0> bool read_alternative_binary(BinaryReader &r, std::size_t index, V &out) {
    if constexpr (I < std::variant_size_v<V>) {
        if (index != I) {
            return read_alternative_binary<V, I + 1>(r, index, out);
        }
        std::variant_alternative_t<I, V> alt{};
        if (!read_binary(r, alt)) {
            return false;
        }
        out.template emplace<I>(std::move(alt));
        return true;
    } else {
        return r.fail("variant index out of range");
    }
}

template <class V> bool read_variant_binary(BinaryReader &r, V &out) {
    std::uint64_t index = 0;
    if (!r.varint(index)) {
        return false;
    }
    if (index >= std::variant_size_v<V>) {
        return r.fail("variant index out of range");
    }
    return read_alternative_binary(r, static_cast<std::size_t>(index), out);
}

template <class T> bool read_fields_binary(BinaryReader &r, T &out) {
    return std::apply([&r, &out](const auto &...f) { return (read_binary(r, out.*(f.member)) && ...); },
                      weave_fields(Type<T>{}));
}

template <class T> bool read_binary(BinaryReader &r, T &out) {
    if constexpr (std::is_same_v<T, bool>) {
        return read_bool_binary(r, out);
    } else if constexpr (std::is_enum_v<T>) {
        return read_enum_binary(r, out);
    } else if constexpr (std::is_integral_v<T>) {
        return read_integer(r, out);
    } else if constexpr (std::is_same_v<T, float> || std::is_same_v<T, double>) {
        return read_float_binary(r, out);
    } else if constexpr (std::is_same_v<T, std::string>) {
        return r.string(out);
    } else if constexpr (is_vector<T>::value) {
        return nested(r, [&r, &out] { return read_elements_binary(r, out); });
    } else if constexpr (is_optional<T>::value) {
        return nested(r, [&r, &out] { return read_optional_binary(r, out); });
    } else if constexpr (is_variant<T>::value) {
        return nested(r, [&r, &out] { return read_variant_binary(r, out); });
    } else if constexpr (Described<T>) {
        return nested(r, [&r, &out] { return read_fields_binary(r, out); });
    } else {
        static_assert(unsupported<T>, "weave::decode: unsupported field type");
        return false;
    }
}

// ---- text encoding -----------------------------------------------------------

template <class T> void write_text(TextWriter &w, const T &v);

template <class E> void write_elements_text(TextWriter &w, const std::vector<E> &v) {
    w.raw("[");
    bool first = true;
    for (const auto &e : v) {
        if (!std::exchange(first, false)) {
            w.raw(",");
        }
        write_text(w, e);
    }
    w.raw("]");
}

template <class T> void write_fields_text(TextWriter &w, const T &v) {
    w.raw("{");
    bool first = true;
    const auto write_field = [&w, &v, &first](const auto &f) {
        if (!std::exchange(first, false)) {
            w.raw(",");
        }
        w.raw(f.name);
        w.raw("=");
        write_text(w, v.*(f.member));
    };
    std::apply([&write_field](const auto &...f) { (write_field(f), ...); }, weave_fields(Type<T>{}));
    w.raw("}");
}

template <class T> void write_text(TextWriter &w, const T &v) {
    if constexpr (std::is_same_v<T, bool>) {
        w.raw(v ? "true" : "false");
    } else if constexpr (std::is_enum_v<T>) {
        require_scoped_enum<T>();
        write_text(w, static_cast<std::underlying_type_t<T>>(v));
    } else if constexpr (std::is_integral_v<T> && std::is_unsigned_v<T>) {
        w.uinteger(static_cast<std::uint64_t>(v));
    } else if constexpr (std::is_integral_v<T>) {
        w.integer(static_cast<std::int64_t>(v));
    } else if constexpr (std::is_floating_point_v<T>) {
        w.real(static_cast<double>(v));
    } else if constexpr (std::is_same_v<T, std::string>) {
        w.string(v);
    } else if constexpr (is_vector<T>::value) {
        write_elements_text(w, v);
    } else if constexpr (is_optional<T>::value) {
        if (v) {
            write_text(w, *v);
        } else {
            w.raw("null");
        }
    } else if constexpr (is_variant<T>::value) {
        w.uinteger(v.index());
        w.raw(":");
        std::visit([&w](const auto &alt) { write_text(w, alt); }, v);
    } else if constexpr (Described<T>) {
        write_fields_text(w, v);
    } else {
        static_assert(unsupported<T>, "weave::to_text: unsupported field type");
    }
}

// ---- text decoding -----------------------------------------------------------

template <class T> bool read_text(TextReader &r, T &out);

inline bool read_bool_text(TextReader &r, bool &out) {
    if (r.keyword("true")) {
        out = true;
        return true;
    }
    if (r.keyword("false")) {
        out = false;
        return true;
    }
    return r.fail("expected true or false");
}

template <class T> bool read_integer_text(TextReader &r, T &out) {
    using Wide = std::conditional_t<std::is_unsigned_v<T>, std::uint64_t, std::int64_t>;
    Wide raw = 0;
    bool parsed = false;
    if constexpr (std::is_unsigned_v<T>) {
        parsed = r.uinteger(raw);
    } else {
        parsed = r.integer(raw);
    }
    if (!parsed) {
        return false;
    }
    if (!fits<T>(raw)) {
        return r.fail("integer out of range");
    }
    out = static_cast<T>(raw);
    return true;
}

template <class T> bool read_enum_text(TextReader &r, T &out) {
    require_scoped_enum<T>();
    std::underlying_type_t<T> raw{};
    if (!read_integer_text(r, raw)) {
        return false;
    }
    out = static_cast<T>(raw);
    return true;
}

/// True when `raw` is a finite number too large for T. NaN and the
/// infinities fit any floating-point type.
template <class T> bool out_of_float_range(double raw) noexcept {
    if constexpr (sizeof(T) < sizeof(double)) {
        constexpr auto limit = static_cast<double>(std::numeric_limits<T>::max());
        return std::isfinite(raw) && std::fabs(raw) > limit;
    } else {
        return false;
    }
}

template <class T> bool read_float_text(TextReader &r, T &out) {
    double raw = 0;
    if (!r.real(raw)) {
        return false;
    }
    if (out_of_float_range<T>(raw)) {
        return r.fail("number out of range");
    }
    out = static_cast<T>(raw);
    return true;
}

template <class E> bool read_elements_text(TextReader &r, std::vector<E> &out) {
    if (!r.expect('[')) {
        return false;
    }
    out.clear();
    if (r.accept(']')) {
        return true;
    }
    for (bool more = true; more; more = r.accept(',')) {
        E element{};
        if (!r.element_allowed(out.size()) || !read_text(r, element)) {
            return false;
        }
        out.push_back(std::move(element));
    }
    return r.expect(']');
}

template <class E> bool read_optional_text(TextReader &r, std::optional<E> &out) {
    if (r.keyword("null")) {
        out.reset();
        return true;
    }
    E inner{};
    if (!read_text(r, inner)) {
        return false;
    }
    out = std::move(inner);
    return true;
}

template <class V, std::size_t I = 0> bool read_alternative_text(TextReader &r, std::size_t index, V &out) {
    if constexpr (I < std::variant_size_v<V>) {
        if (index != I) {
            return read_alternative_text<V, I + 1>(r, index, out);
        }
        std::variant_alternative_t<I, V> alt{};
        if (!read_text(r, alt)) {
            return false;
        }
        out.template emplace<I>(std::move(alt));
        return true;
    } else {
        return r.fail("variant index out of range");
    }
}

template <class V> bool read_variant_text(TextReader &r, V &out) {
    std::uint64_t index = 0;
    if (!r.uinteger(index) || !r.expect(':')) {
        return false;
    }
    if (index >= std::variant_size_v<V>) {
        return r.fail("variant index out of range");
    }
    return read_alternative_text(r, static_cast<std::size_t>(index), out);
}

template <class T> bool read_fields_text(TextReader &r, T &out) {
    if (!r.expect('{')) {
        return false;
    }
    bool first = true;
    const auto read_field = [&r, &out, &first](const auto &f) {
        if (!std::exchange(first, false) && !r.expect(',')) {
            return false;
        }
        return r.name(f.name) && r.expect('=') && read_text(r, out.*(f.member));
    };
    const bool fields_ok =
        std::apply([&read_field](const auto &...f) { return (read_field(f) && ...); }, weave_fields(Type<T>{}));
    return fields_ok && r.expect('}');
}

template <class T> bool read_text(TextReader &r, T &out) {
    if constexpr (std::is_same_v<T, bool>) {
        return read_bool_text(r, out);
    } else if constexpr (std::is_enum_v<T>) {
        return read_enum_text(r, out);
    } else if constexpr (std::is_integral_v<T>) {
        return read_integer_text(r, out);
    } else if constexpr (std::is_floating_point_v<T>) {
        return read_float_text(r, out);
    } else if constexpr (std::is_same_v<T, std::string>) {
        return r.string(out);
    } else if constexpr (is_vector<T>::value) {
        return nested(r, [&r, &out] { return read_elements_text(r, out); });
    } else if constexpr (is_optional<T>::value) {
        return nested(r, [&r, &out] { return read_optional_text(r, out); });
    } else if constexpr (is_variant<T>::value) {
        return nested(r, [&r, &out] { return read_variant_text(r, out); });
    } else if constexpr (Described<T>) {
        return nested(r, [&r, &out] { return read_fields_text(r, out); });
    } else {
        static_assert(unsupported<T>, "weave::from_text: unsupported field type");
        return false;
    }
}

} // namespace detail

/// Compact binary encoding (varints, zigzag for signed, little-endian floats,
/// length-prefixed strings and vectors, fields in declaration order).
template <class T> std::vector<std::byte> encode(const T &value) {
    std::vector<std::byte> out;
    detail::BinaryWriter writer(out);
    detail::write_binary(writer, value);
    return out;
}

template <class T>
    requires std::default_initializable<T>
Result<T> decode(std::span<const std::byte> bytes, DecodeLimits limits = {}) {
    detail::BinaryReader reader(bytes, limits);
    T value{};
    if (!detail::read_binary(reader, value)) {
        return Result<T>(reader.take_error());
    }
    if (!reader.at_end()) {
        reader.fail("trailing bytes after message");
        return Result<T>(reader.take_error());
    }
    return Result<T>(std::move(value));
}

/// One-line text encoding: {name=value,...}, "strings", [lists], null, index:variant.
template <class T> std::string to_text(const T &value) {
    std::string out;
    detail::TextWriter writer(out);
    detail::write_text(writer, value);
    return out;
}

template <class T>
    requires std::default_initializable<T>
Result<T> from_text(std::string_view text, DecodeLimits limits = {}) {
    detail::TextReader reader(text, limits);
    T value{};
    if (!detail::read_text(reader, value)) {
        return Result<T>(reader.take_error());
    }
    if (!reader.at_end()) {
        reader.fail("trailing characters after message");
        return Result<T>(reader.take_error());
    }
    return Result<T>(std::move(value));
}

} // namespace weave
