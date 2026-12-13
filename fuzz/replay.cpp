// Runs a fuzz target over files given on the command line, so the seed corpus
// and every saved crash run as ordinary tests with any compiler.
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size);

namespace {

int replay_file(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::cerr << std::format("cannot open {}\n", path.string());
        return 1;
    }
    const std::vector<char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    std::vector<std::uint8_t> data(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        data[i] = static_cast<std::uint8_t>(bytes[i]);
    }
    LLVMFuzzerTestOneInput(data.data(), data.size());
    return 0;
}

/// The files to replay: each argument, or every file under it if it is a directory.
std::vector<std::filesystem::path> inputs(const std::vector<std::filesystem::path> &roots) {
    std::vector<std::filesystem::path> files;
    for (const auto &root : roots) {
        if (!std::filesystem::is_directory(root)) {
            files.push_back(root);
            continue;
        }
        for (const auto &entry : std::filesystem::recursive_directory_iterator(root)) {
            if (entry.is_regular_file()) {
                files.push_back(entry.path());
            }
        }
    }
    return files;
}

} // namespace

namespace {

int program(int argc, char **argv) {
    int failures = 0;
    const auto files = inputs(std::vector<std::filesystem::path>(argv + 1, argv + argc));
    for (const auto &file : files) {
        failures += replay_file(file);
    }
    std::cout << std::format("replayed {} inputs\n", files.size());
    return failures == 0 && !files.empty() ? 0 : 1;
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
