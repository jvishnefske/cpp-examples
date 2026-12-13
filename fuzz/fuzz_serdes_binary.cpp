// libFuzzer target for the binary decoder.
//
// Properties checked on every input:
//  - decoding never crashes, leaks, or reads out of bounds (sanitizers);
//  - a rejected input reports an offset inside the input;
//  - an accepted input is canonical: encoding the value gives back exactly
//    the input bytes, so there is one encoding per value;
//  - an accepted value survives the text format unchanged.
#include "schema.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace {

void check(std::span<const std::byte> input, weave::DecodeLimits limits) {
    const auto decoded = weave::decode<fuzz::Message>(input, limits);
    if (!decoded.ok()) {
        if (decoded.error().offset > input.size()) {
            fuzz::fail("binary error offset is past the end of the input");
        }
        return;
    }
    const auto again = weave::encode(decoded.value());
    if (!std::ranges::equal(again, input)) {
        fuzz::fail("binary encoding is not canonical");
    }
    const auto text = weave::to_text(decoded.value());
    const auto via_text = weave::from_text<fuzz::Message>(text);
    if (!via_text.ok()) {
        fuzz::fail("text written by to_text does not parse");
    }
    if (!std::ranges::equal(weave::encode(via_text.value()), input)) {
        fuzz::fail("value changed on its way through the text format");
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    const std::span input{reinterpret_cast<const std::byte *>(data), size};
    check(input, weave::DecodeLimits{});
    check(input, fuzz::tight);
    return 0;
}
