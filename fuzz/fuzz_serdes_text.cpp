// libFuzzer target for the text parser.
//
// Properties checked on every input:
//  - parsing never crashes, leaks, or reads out of bounds (sanitizers);
//  - a rejected input reports an offset inside the input;
//  - an accepted value prints to text that parses back to the same value,
//    and printing is stable (print, parse, print gives the same text);
//  - an accepted value survives the binary format unchanged.
#include "schema.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace {

void check(std::string_view input, weave::DecodeLimits limits) {
    const auto parsed = weave::from_text<fuzz::Message>(input, limits);
    if (!parsed.ok()) {
        if (parsed.error().offset > input.size()) {
            fuzz::fail("text error offset is past the end of the input");
        }
        return;
    }
    const auto printed = weave::to_text(parsed.value());
    const auto reparsed = weave::from_text<fuzz::Message>(printed);
    if (!reparsed.ok()) {
        fuzz::fail("text written by to_text does not parse");
    }
    if (weave::to_text(reparsed.value()) != printed) {
        fuzz::fail("printing is not stable");
    }
    const auto bytes = weave::encode(parsed.value());
    const auto via_binary = weave::decode<fuzz::Message>(bytes);
    if (!via_binary.ok()) {
        fuzz::fail("bytes written by encode do not decode");
    }
    if (weave::to_text(via_binary.value()) != printed) {
        fuzz::fail("value changed on its way through the binary format");
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    const std::string_view input{reinterpret_cast<const char *>(data), size};
    check(input, weave::DecodeLimits{});
    check(input, fuzz::tight);
    return 0;
}
