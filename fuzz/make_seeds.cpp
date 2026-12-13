// Writes the seed corpus: a few valid messages in each format. Run it from
// the repository root with `just seeds`; the output is committed.
#include "schema.hpp"

#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace {

std::vector<fuzz::Message> samples() {
    using fuzz::Leaf;
    using fuzz::Level;
    using fuzz::Node;
    std::vector<fuzz::Message> out;
    out.emplace_back();
    out.push_back(fuzz::Message{
        .version = 1,
        .nodes = {Node{.flag = true,
                       .level = Level::high,
                       .small = 255,
                       .signed_value = -42,
                       .big = std::numeric_limits<std::uint64_t>::max(),
                       .ratio = 0.5F,
                       .leaves = {Leaf{"alpha", 1.25, std::int16_t{-7}}, Leaf{"tab\there \"quoted\"", -0.0, {}}},
                       .grid = {{1, -2, 3}, {}, {std::numeric_limits<std::int64_t>::min()}},
                       .choice = std::string{"text choice"}}},
        .comment = std::string{"line one\nline two"},
    });
    out.push_back(fuzz::Message{
        .version = 7,
        .nodes = {Node{.choice = Leaf{"nested", 3.5, std::int16_t{100}}},
                  Node{.level = Level::mid, .choice = std::vector<Level>{Level::low, Level::high}},
                  Node{.choice = std::uint32_t{123456}}},
        .comment = {},
    });
    return out;
}

void write(const std::filesystem::path &path, std::span<const char> data) {
    std::ofstream out(path, std::ios::binary);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::vector<char> as_chars(const std::vector<std::byte> &bytes) {
    std::vector<char> chars;
    chars.reserve(bytes.size());
    for (const std::byte b : bytes) {
        chars.push_back(static_cast<char>(std::to_integer<unsigned char>(b)));
    }
    return chars;
}

} // namespace

namespace {

int program(int argc, char **argv) {
    const std::filesystem::path root = argc > 1 ? argv[1] : "fuzz/corpus";
    std::filesystem::create_directories(root / "binary");
    std::filesystem::create_directories(root / "text");
    int n = 0;
    for (const auto &message : samples()) {
        const auto bytes = weave::encode(message);
        const auto text = weave::to_text(message);
        write(root / "binary" / std::format("seed-{}.bin", n), as_chars(bytes));
        write(root / "text" / std::format("seed-{}.txt", n), text);
        ++n;
    }
    std::cout << std::format("wrote {} seeds per format under {}\n", n, root.string());
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    try {
        return program(argc, argv);
    } catch (const std::exception &e) {
        std::cerr << "error: " << e.what() << '\n';
    } catch (...) {
        std::cerr << "error: unknown exception\n";
    }
    return 1;
}
