// The message shape both serdes fuzz targets decode into. It uses every kind
// of field the codecs support, nested, so one input can reach all of them.
#pragma once

#include "weave/serdes.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace fuzz {

enum class Level : std::uint8_t { low, mid, high };

struct Leaf {
    std::string name{};
    double reading{};
    std::optional<std::int16_t> offset{};
};
constexpr auto weave_fields(weave::Type<Leaf>) {
    return weave::fields(weave::field("name", &Leaf::name), weave::field("reading", &Leaf::reading),
                         weave::field("offset", &Leaf::offset));
}

struct Node {
    bool flag{};
    Level level{};
    std::uint8_t small{};
    std::int32_t signed_value{};
    std::uint64_t big{};
    float ratio{};
    std::vector<Leaf> leaves{};
    std::vector<std::vector<std::int64_t>> grid{};
    std::variant<std::uint32_t, std::string, Leaf, std::vector<Level>> choice{};
};
constexpr auto weave_fields(weave::Type<Node>) {
    return weave::fields(weave::field("flag", &Node::flag), weave::field("level", &Node::level),
                         weave::field("small", &Node::small), weave::field("signed_value", &Node::signed_value),
                         weave::field("big", &Node::big), weave::field("ratio", &Node::ratio),
                         weave::field("leaves", &Node::leaves), weave::field("grid", &Node::grid),
                         weave::field("choice", &Node::choice));
}

struct Message {
    std::uint32_t version{};
    std::vector<Node> nodes{};
    std::optional<std::string> comment{};
};
constexpr auto weave_fields(weave::Type<Message>) {
    return weave::fields(weave::field("version", &Message::version), weave::field("nodes", &Message::nodes),
                         weave::field("comment", &Message::comment));
}

/// Tight limits, so the fuzzer also reaches the depth and size checks.
inline constexpr weave::DecodeLimits tight{.max_elements = 64, .max_depth = 4};

/// Stop the run with a message the fuzzer reports as a crash.
[[noreturn]] void fail(const char *what);

} // namespace fuzz
