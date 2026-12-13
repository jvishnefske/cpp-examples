// Describe a struct once and get a compact binary form and a readable text
// form. Decoding treats its input as hostile: it never throws on bad data,
// never reads out of bounds and reports where the input went wrong.
//
// Replaces the old trivialJson, json-node2 and serialization examples.
#include "weave/weave.hpp"

#include <cstdint>
#include <exception>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace {
namespace telemetry {

enum class Severity : std::uint8_t { info, warning, fault };

struct Sample {
    std::string channel;
    double value{};
    std::int64_t at_ms{};
};
constexpr auto weave_fields(weave::Type<Sample>) {
    return weave::fields(weave::field("channel", &Sample::channel), weave::field("value", &Sample::value),
                         weave::field("at_ms", &Sample::at_ms));
}

struct Report {
    std::string device;
    Severity severity{Severity::info};
    std::vector<Sample> samples;
    std::optional<std::string> note;
    std::variant<std::uint32_t, std::string> firmware;
};
constexpr auto weave_fields(weave::Type<Report>) {
    return weave::fields(weave::field("device", &Report::device), weave::field("severity", &Report::severity),
                         weave::field("samples", &Report::samples), weave::field("note", &Report::note),
                         weave::field("firmware", &Report::firmware));
}

} // namespace telemetry
} // namespace

namespace {

int program() {
    const telemetry::Report report{
        "pump-7",
        telemetry::Severity::warning,
        {{"pressure", 3.25, 1000}, {"temp", 71.5, 1010}},
        "seal wear \"suspected\"",
        std::string("2.4.1"),
    };

    const auto bytes = weave::encode(report);
    const auto text = weave::to_text(report);
    std::cout << std::format("binary: {} bytes\ntext:   {}\n", bytes.size(), text);

    const auto from_bytes = weave::decode<telemetry::Report>(bytes);
    const auto from_text = weave::from_text<telemetry::Report>(text);
    const bool round_trip = from_bytes.ok() && from_text.ok() && weave::to_text(from_bytes.value()) == text &&
                            weave::to_text(from_text.value()) == text;
    std::cout << std::format("round trip: {}\n", round_trip ? "ok" : "FAILED");

    // Hostile input is rejected with a reason and a position.
    auto corrupted = bytes;
    corrupted[0] = std::byte{0xff}; // the device name's length now runs into the next byte
    const auto bad_binary = weave::decode<telemetry::Report>(corrupted);
    const auto bad_text = weave::from_text<telemetry::Report>(R"({device="x",severity=9,samples=[}")");
    if (!bad_binary.ok()) {
        std::cout << std::format("corrupted binary rejected at byte {}: {}\n", bad_binary.error().offset,
                                 bad_binary.error().message);
    }
    if (!bad_text.ok()) {
        std::cout << std::format("bad text rejected at character {}: {}\n", bad_text.error().offset,
                                 bad_text.error().message);
    }
    return (round_trip && !bad_binary.ok() && !bad_text.ok()) ? 0 : 1;
}

} // namespace

int main() {
    try {
        return program();
    } catch (const std::exception &e) {
        std::cerr << "error: " << e.what() << '\n';
    } catch (...) {
        std::cerr << "error: unknown exception\n";
    }
    return 1;
}
