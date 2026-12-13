// Byte-level readers and writers behind weave/serdes.hpp. Every read checks
// bounds before touching the input and records the first error with its offset.
#include "weave/serdes.hpp"

#include <array>
#include <charconv>
#include <system_error>

namespace weave::detail {

namespace {

constexpr std::size_t max_varint_bytes = 10;
constexpr std::uint8_t varint_payload = 0x7F;
constexpr std::uint8_t varint_more = 0x80;
constexpr std::byte payload_bits{varint_payload};
constexpr std::byte more_bit{varint_more};
constexpr std::byte low_nibble{0x0F};
constexpr unsigned nibble_shift = 4;
constexpr unsigned bits_per_byte = 8;
constexpr unsigned varint_shift = 7;

constexpr char hex_digit(std::byte nibble) noexcept {
    const auto value = std::to_integer<unsigned>(nibble);
    return static_cast<char>(value < 10U ? '0' + value : 'a' + (value - 10U));
}

constexpr bool is_space(char c) noexcept { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

constexpr int hex_value(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

constexpr bool is_control(char c) noexcept {
    const auto code = static_cast<unsigned char>(c);
    return code < 0x20U || code == 0x7FU;
}

template <class Int> void append_number(std::string &out, Int value) {
    std::array<char, 32> buffer{};
    const auto [end, ec] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    if (ec == std::errc{}) {
        out.append(buffer.data(), end);
    }
}

} // namespace

// ---- BinaryWriter -----------------------------------------------------------

void BinaryWriter::varint(std::uint64_t v) {
    while (v >= varint_more) {
        out_->push_back(static_cast<std::byte>((v & varint_payload) | varint_more));
        v >>= varint_shift;
    }
    out_->push_back(static_cast<std::byte>(v));
}

void BinaryWriter::fixed32(std::uint32_t v) {
    for (unsigned i = 0; i < sizeof(v); ++i) {
        out_->push_back(static_cast<std::byte>((v >> (i * bits_per_byte)) & 0xFFU));
    }
}

void BinaryWriter::fixed64(std::uint64_t v) {
    for (unsigned i = 0; i < sizeof(v); ++i) {
        out_->push_back(static_cast<std::byte>((v >> (i * bits_per_byte)) & 0xFFU));
    }
}

void BinaryWriter::raw(std::span<const std::byte> bytes) { out_->insert(out_->end(), bytes.begin(), bytes.end()); }

// ---- BinaryReader -----------------------------------------------------------

bool BinaryReader::fail(std::string_view message) {
    if (!failed_) {
        failed_ = true;
        error_ = DecodeError{std::string(message), pos_};
    }
    return false;
}

bool BinaryReader::enter() {
    if (depth_ >= limits_.max_depth) {
        return fail("nesting too deep");
    }
    ++depth_;
    return true;
}

bool BinaryReader::varint(std::uint64_t &v) {
    std::uint64_t result = 0;
    for (std::size_t i = 0; i < max_varint_bytes; ++i) {
        if (pos_ >= in_.size()) {
            return fail("unexpected end of input in varint");
        }
        const std::byte byte = in_[pos_];
        const auto payload = std::to_integer<std::uint64_t>(byte & payload_bits);
        if (i == max_varint_bytes - 1 && payload > 1) {
            return fail("varint overflows 64 bits");
        }
        result |= payload << (i * varint_shift);
        ++pos_;
        if ((byte & more_bit) != std::byte{0}) {
            continue;
        }
        if (byte == std::byte{0} && i > 0) {
            return fail("varint is not in canonical form");
        }
        v = result;
        return true;
    }
    return fail("varint longer than 10 bytes");
}

bool BinaryReader::fixed32(std::uint32_t &v) {
    if (in_.size() - pos_ < sizeof(v)) {
        return fail("unexpected end of input in 32-bit value");
    }
    std::uint32_t result = 0;
    for (unsigned i = 0; i < sizeof(v); ++i) {
        result |= std::uint32_t{std::to_integer<std::uint8_t>(in_[pos_ + i])} << (i * bits_per_byte);
    }
    pos_ += sizeof(v);
    v = result;
    return true;
}

bool BinaryReader::fixed64(std::uint64_t &v) {
    if (in_.size() - pos_ < sizeof(v)) {
        return fail("unexpected end of input in 64-bit value");
    }
    std::uint64_t result = 0;
    for (unsigned i = 0; i < sizeof(v); ++i) {
        result |= std::uint64_t{std::to_integer<std::uint8_t>(in_[pos_ + i])} << (i * bits_per_byte);
    }
    pos_ += sizeof(v);
    v = result;
    return true;
}

bool BinaryReader::count(std::size_t &n, std::size_t min_element_size) {
    std::uint64_t raw = 0;
    if (!varint(raw)) {
        return false;
    }
    if (raw > limits_.max_elements) {
        return fail("too many elements");
    }
    const std::size_t remaining = in_.size() - pos_;
    if (const std::size_t per_element = min_element_size == 0 ? 1 : min_element_size; raw > remaining / per_element) {
        return fail("element count exceeds remaining input");
    }
    n = static_cast<std::size_t>(raw);
    return true;
}

bool BinaryReader::string(std::string &s) {
    std::uint64_t length = 0;
    if (!varint(length)) {
        return false;
    }
    if (length > in_.size() - pos_) {
        return fail("string length exceeds remaining input");
    }
    const auto bytes = in_.subspan(pos_, static_cast<std::size_t>(length));
    s.resize(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        s[i] = static_cast<char>(std::to_integer<unsigned char>(bytes[i]));
    }
    pos_ += bytes.size();
    return true;
}

// ---- TextWriter -------------------------------------------------------------

void TextWriter::raw(std::string_view s) { out_->append(s); }

void TextWriter::string(std::string_view s) {
    out_->push_back('"');
    for (const char c : s) {
        if (c == '"' || c == '\\') {
            out_->push_back('\\');
            out_->push_back(c);
        } else if (c == '\n') {
            out_->append("\\n");
        } else if (c == '\t') {
            out_->append("\\t");
        } else if (c == '\r') {
            out_->append("\\r");
        } else if (is_control(c)) {
            const auto code = static_cast<std::byte>(c);
            out_->append("\\u00");
            out_->push_back(hex_digit(code >> nibble_shift));
            out_->push_back(hex_digit(code & low_nibble));
        } else {
            out_->push_back(c);
        }
    }
    out_->push_back('"');
}

void TextWriter::integer(std::int64_t v) { append_number(*out_, v); }

void TextWriter::uinteger(std::uint64_t v) { append_number(*out_, v); }

void TextWriter::real(double v) { append_number(*out_, v); }

// ---- TextReader -------------------------------------------------------------

bool TextReader::fail(std::string_view message) {
    if (!failed_) {
        failed_ = true;
        error_ = DecodeError{std::string(message), pos_};
    }
    return false;
}

bool TextReader::enter() {
    if (depth_ >= limits_.max_depth) {
        return fail("nesting too deep");
    }
    ++depth_;
    return true;
}

void TextReader::skip_space() noexcept {
    while (pos_ < in_.size() && is_space(in_[pos_])) {
        ++pos_;
    }
}

bool TextReader::at_end() {
    skip_space();
    return pos_ == in_.size();
}

bool TextReader::accept(char c) {
    skip_space();
    if (pos_ < in_.size() && in_[pos_] == c) {
        ++pos_;
        return true;
    }
    return false;
}

bool TextReader::expect(char c) {
    if (accept(c)) {
        return true;
    }
    std::string message = "expected '";
    message.push_back(c);
    message.push_back('\'');
    return fail(message);
}

bool TextReader::keyword(std::string_view word) {
    skip_space();
    if (in_.substr(pos_).starts_with(word)) {
        pos_ += word.size();
        return true;
    }
    return false;
}

bool TextReader::name(std::string_view expected) {
    if (keyword(expected)) {
        return true;
    }
    std::string message = "expected field '";
    message.append(expected);
    message.push_back('\'');
    return fail(message);
}

bool TextReader::element_allowed(std::size_t count) {
    if (count >= limits_.max_elements) {
        return fail("too many elements");
    }
    return true;
}

bool TextReader::hex_escape(std::string &s) {
    constexpr std::size_t hex_length = 4;
    constexpr int hex_base = 16;
    constexpr int max_code = 0xFF;
    if (in_.size() - pos_ < hex_length) {
        return fail("short \\u escape");
    }
    int value = 0;
    for (const char c : in_.substr(pos_, hex_length)) {
        const int digit = hex_value(c);
        if (digit < 0) {
            return fail("bad hex digit in \\u escape");
        }
        value = value * hex_base + digit;
    }
    if (value > max_code) {
        return fail("\\u escape above 00ff");
    }
    s.push_back(static_cast<char>(static_cast<unsigned char>(value)));
    pos_ += hex_length;
    return true;
}

bool TextReader::escape(std::string &s) {
    if (in_.size() - pos_ < 2) {
        return fail("unterminated escape");
    }
    const char code = in_[pos_ + 1];
    pos_ += 2;
    switch (code) {
    case '"':
    case '\\':
        s.push_back(code);
        return true;
    case 'n':
        s.push_back('\n');
        return true;
    case 't':
        s.push_back('\t');
        return true;
    case 'r':
        s.push_back('\r');
        return true;
    case 'u':
        return hex_escape(s);
    default:
        return fail("unknown escape");
    }
}

bool TextReader::string(std::string &s) {
    if (!expect('"')) {
        return false;
    }
    s.clear();
    while (pos_ < in_.size()) {
        const char c = in_[pos_];
        if (c == '"') {
            ++pos_;
            return true;
        }
        if (is_control(c)) {
            return fail("control character in string");
        }
        if (c == '\\') {
            if (!escape(s)) {
                return false;
            }
        } else {
            s.push_back(c);
            ++pos_;
        }
    }
    return fail("unterminated string");
}

bool TextReader::integer(std::int64_t &v) {
    skip_space();
    const char *first = in_.data() + pos_;
    const char *last = in_.data() + in_.size();
    const auto [end, ec] = std::from_chars(first, last, v);
    if (ec != std::errc{}) {
        return fail(ec == std::errc::result_out_of_range ? "integer out of range" : "expected integer");
    }
    pos_ += static_cast<std::size_t>(end - first);
    return true;
}

bool TextReader::uinteger(std::uint64_t &v) {
    skip_space();
    const char *first = in_.data() + pos_;
    const char *last = in_.data() + in_.size();
    const auto [end, ec] = std::from_chars(first, last, v);
    if (ec != std::errc{}) {
        return fail(ec == std::errc::result_out_of_range ? "integer out of range" : "expected unsigned integer");
    }
    pos_ += static_cast<std::size_t>(end - first);
    return true;
}

bool TextReader::real(double &v) {
    skip_space();
    const char *first = in_.data() + pos_;
    const char *last = in_.data() + in_.size();
    const auto [end, ec] = std::from_chars(first, last, v);
    if (ec != std::errc{}) {
        return fail(ec == std::errc::result_out_of_range ? "number out of range" : "expected number");
    }
    pos_ += static_cast<std::size_t>(end - first);
    return true;
}

} // namespace weave::detail
