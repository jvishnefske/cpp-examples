#include "weave/serdes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace {
namespace sample {

enum class Unit : std::uint8_t { celsius, kelvin };

struct Reading {
    std::string sensor;
    double value{};
    std::int64_t seq{};
    Unit unit{Unit::celsius};
    std::optional<float> error;

    friend bool operator==(const Reading &, const Reading &) = default;
};
constexpr auto weave_fields(weave::Type<Reading>) {
    return weave::fields(weave::field("sensor", &Reading::sensor), weave::field("value", &Reading::value),
                         weave::field("seq", &Reading::seq), weave::field("unit", &Reading::unit),
                         weave::field("error", &Reading::error));
}

struct Batch {
    std::vector<Reading> readings;
    std::variant<std::int32_t, std::string> tag;
    bool final_batch{};

    friend bool operator==(const Batch &, const Batch &) = default;
};
constexpr auto weave_fields(weave::Type<Batch>) {
    return weave::fields(weave::field("readings", &Batch::readings), weave::field("tag", &Batch::tag),
                         weave::field("final", &Batch::final_batch));
}

Batch example() {
    return Batch{
        {Reading{"t1", 21.5, -3, Unit::celsius, std::nullopt},
         Reading{"quote \" and \\ and \n", -0.125, std::numeric_limits<std::int64_t>::min(), Unit::kelvin, 1.5F}},
        std::string("night"),
        true};
}

std::vector<std::byte> bytes(std::initializer_list<int> values) {
    std::vector<std::byte> out;
    for (const int v : values) {
        out.push_back(static_cast<std::byte>(v));
    }
    return out;
}

} // namespace sample
} // namespace

TEST_CASE("binary round trip") {
    const auto batch = sample::example();
    const auto encoded = weave::encode(batch);
    const auto decoded = weave::decode<sample::Batch>(encoded);
    REQUIRE(decoded.ok());
    REQUIRE(decoded.value() == batch);
}

TEST_CASE("readings and batches are equal only when every field is") {
    const sample::Reading reading{"a", 1.5, 3, sample::Unit::kelvin, 0.25F};
    const sample::Reading same{"a", 1.5, 3, sample::Unit::kelvin, 0.25F};
    std::array<sample::Reading, 5> one_field_differs;
    one_field_differs.fill(reading);
    one_field_differs[0].sensor = "b";
    one_field_differs[1].value = 2.5;
    one_field_differs[2].seq = 4;
    one_field_differs[3].unit = sample::Unit::celsius;
    one_field_differs[4].error.reset();
    REQUIRE(reading == same);
    REQUIRE(
        std::ranges::none_of(one_field_differs, [&reading](const sample::Reading &other) { return other == reading; }));

    const auto batch = sample::example();
    const auto same_batch = sample::example();
    std::array<sample::Batch, 3> one_member_differs;
    one_member_differs.fill(batch);
    one_member_differs[0].readings.pop_back();
    one_member_differs[1].tag = std::int32_t{7};
    one_member_differs[2].final_batch = false;
    REQUIRE(batch == same_batch);
    REQUIRE(std::ranges::none_of(one_member_differs, [&batch](const sample::Batch &other) { return other == batch; }));
}

TEST_CASE("text round trip and format") {
    const sample::Reading reading{"a", 1.5, 3, sample::Unit::kelvin, std::nullopt};
    REQUIRE(weave::to_text(reading) == R"({sensor="a",value=1.5,seq=3,unit=1,error=null})");
    const auto batch = sample::example();
    const auto text = weave::to_text(batch);
    const auto parsed = weave::from_text<sample::Batch>(text);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value() == batch);
}

TEST_CASE("text accepts whitespace between tokens") {
    const auto parsed =
        weave::from_text<sample::Reading>(" { sensor = \"b\" , value = 2 , seq = -1 , unit = 0 , error = 0.5 } ");
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().error == 0.5F);
}

TEST_CASE("binary decoding rejects malformed input with an offset") {
    using sample::bytes;
    SECTION("truncated") {
        auto encoded = weave::encode(sample::example());
        encoded.pop_back();
        REQUIRE_FALSE(weave::decode<sample::Batch>(encoded).ok());
    }
    SECTION("trailing bytes") {
        auto encoded = weave::encode(sample::example());
        encoded.push_back(std::byte{0});
        const auto r = weave::decode<sample::Batch>(encoded);
        REQUIRE_FALSE(r.ok());
        REQUIRE(r.error().offset == encoded.size() - 1);
    }
    SECTION("huge length prefix does not allocate") {
        const auto r = weave::decode<std::vector<std::int64_t>>(bytes({0xff, 0xff, 0xff, 0xff, 0x0f}));
        REQUIRE_FALSE(r.ok());
    }
    SECTION("non-canonical varint") { REQUIRE_FALSE(weave::decode<std::uint32_t>(bytes({0x80, 0x00})).ok()); }
    SECTION("varint overflow") {
        REQUIRE_FALSE(
            weave::decode<std::uint64_t>(bytes({0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02})).ok());
    }
    SECTION("out of range integer") { REQUIRE_FALSE(weave::decode<std::uint8_t>(bytes({0x80, 0x02})).ok()); }
    SECTION("bad bool") { REQUIRE_FALSE(weave::decode<bool>(bytes({0x02})).ok()); }
    SECTION("bad variant index") {
        REQUIRE_FALSE((weave::decode<std::variant<std::int32_t, std::string>>(bytes({0x05, 0x00}))).ok());
    }
    SECTION("value() on an error throws") {
        const auto r = weave::decode<bool>(bytes({0x07}));
        REQUIRE_THROWS_AS(r.value(), weave::DecodeFailed);
        try {
            (void)r.value();
        } catch (const weave::DecodeFailed &e) {
            REQUIRE(e.offset() == r.error().offset);
        }
    }
}

TEST_CASE("text decoding rejects malformed input") {
    REQUIRE_FALSE(weave::from_text<sample::Reading>("{sensor=\"a\"}").ok());
    REQUIRE_FALSE(weave::from_text<sample::Reading>(R"({value=1,sensor="a",seq=1,unit=0,error=null})").ok());
    REQUIRE_FALSE(weave::from_text<std::string>("\"unterminated").ok());
    REQUIRE_FALSE(weave::from_text<std::string>("\"bad \\q escape\"").ok());
    REQUIRE_FALSE(weave::from_text<std::string>("\"\\u0100\"").ok());
    REQUIRE_FALSE(weave::from_text<std::int8_t>("200").ok());
    REQUIRE_FALSE(weave::from_text<float>("1e300").ok());
    REQUIRE_FALSE(weave::from_text<std::vector<int>>("[1,2").ok());
    REQUIRE_FALSE(weave::from_text<std::vector<int>>("[1,2] x").ok());
}

TEST_CASE("text escapes control characters and reads them back") {
    const std::string controls = "a\rb\x01\x1f";
    const auto text = weave::to_text(controls);
    REQUIRE(text == R"("a\rb\u0001\u001f")");
    const auto back = weave::from_text<std::string>(text);
    REQUIRE(back.ok());
    REQUIRE(back.value() == controls);

    const auto mixed_case = weave::from_text<std::string>(R"("\u00Ab\u00fF")");
    REQUIRE(mixed_case.ok());
    REQUIRE(mixed_case.value() == "\xAB\xFF");

    REQUIRE_FALSE(weave::from_text<std::string>(R"("\u00")").ok());
    REQUIRE_FALSE(weave::from_text<std::string>(R"("\u00zz")").ok());
    REQUIRE_FALSE(weave::from_text<std::string>(R"("\)").ok());
    REQUIRE_FALSE(weave::from_text<std::string>("\"a\x01\"").ok());
}

TEST_CASE("nesting depth is limited") {
    std::string deep(200, '[');
    deep += std::string(200, ']');
    using Nested = std::vector<std::vector<std::vector<std::vector<int>>>>;
    REQUIRE_FALSE(weave::from_text<Nested>(deep).ok());
    weave::DecodeLimits tight;
    tight.max_depth = 2;
    REQUIRE_FALSE(weave::from_text<Nested>("[[[[]]]]", tight).ok());
    REQUIRE(weave::from_text<Nested>("[[[[]]]]").ok());
}

TEST_CASE("special floating point values survive text") {
    const auto inf = weave::from_text<double>(weave::to_text(std::numeric_limits<double>::infinity()));
    REQUIRE(inf.ok());
    REQUIRE(std::isinf(inf.value()));
    const auto nan = weave::from_text<double>(weave::to_text(std::numeric_limits<double>::quiet_NaN()));
    REQUIRE(nan.ok());
    REQUIRE(std::isnan(nan.value()));
}

TEST_CASE("NaN has one binary encoding") {
    // A NaN with a payload is written as the plain quiet NaN of its sign...
    const auto payload = std::bit_cast<double>(std::uint64_t{0xfff6000000000064});
    REQUIRE(std::isnan(payload));
    const auto bytes = weave::encode(payload);
    REQUIRE(bytes == weave::encode(-std::numeric_limits<double>::quiet_NaN()));
    const auto back = weave::decode<double>(bytes);
    REQUIRE(back.ok());
    REQUIRE(std::isnan(back.value()));
    REQUIRE(std::signbit(back.value()));

    // ...and the decoder refuses any other NaN bits, so decode then encode
    // always gives back the input.
    std::vector<std::byte> raw(8);
    const auto bits = std::bit_cast<std::uint64_t>(payload);
    for (std::size_t i = 0; i < raw.size(); ++i) {
        raw[i] = static_cast<std::byte>((bits >> (8 * i)) & 0xffU);
    }
    REQUIRE_FALSE(weave::decode<double>(raw).ok());

    const auto float_nan = weave::decode<float>(weave::encode(std::numeric_limits<float>::quiet_NaN()));
    REQUIRE(float_nan.ok());
    REQUIRE(std::isnan(float_nan.value()));
}

TEST_CASE("float infinities survive text, out-of-range floats do not parse") {
    for (const float v : {std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                          std::numeric_limits<float>::max(), std::numeric_limits<float>::denorm_min()}) {
        const auto back = weave::from_text<float>(weave::to_text(v));
        REQUIRE(back.ok());
        REQUIRE(back.value() == v);
    }
    REQUIRE_FALSE(weave::from_text<float>("1e39").ok());
    REQUIRE_FALSE(weave::from_text<float>("-1e39").ok());
}
