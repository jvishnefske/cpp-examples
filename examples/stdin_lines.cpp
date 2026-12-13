// Standard input as a live stream: each line is an event stamped with the
// time it arrived. Reading happens on the thread pool, so a slow typist never
// blocks the rest of the program.
//
//   printf 'the quick\nbrown fox jumps\n' | ./stdin_lines
//
// Replaces the old asyncStdin, asyncio and isatty examples.
#include "weave/weave.hpp"

#include <exception>
#include <format>
#include <iostream>
#include <string>

namespace {

struct Totals {
    std::size_t lines = 0;
    std::size_t words = 0;
    std::size_t longest = 0;
};

std::size_t words_in(const std::string &line) {
    std::size_t words = 0;
    bool in_word = false;
    for (const char c : line) {
        const bool space = c == ' ' || c == '\t';
        words += (!space && !in_word) ? 1 : 0;
        in_word = !space;
    }
    return words;
}

Totals add(Totals t, const std::string &line) {
    ++t.lines;
    t.words += words_in(line);
    t.longest = std::max(t.longest, line.size());
    return t;
}

weave::Task<Totals> run() { co_return co_await weave::io::stdin_lines().fold(Totals{}, add); }

} // namespace

namespace {

int program() {
    if (weave::io::stdin_is_terminal()) {
        std::cout << "type some lines, then end input with Ctrl-D\n";
    }
    weave::Runtime runtime;
    const Totals totals = runtime.block_on(run());
    std::cout << std::format("{} lines, {} words, longest line {} characters\n", totals.lines, totals.words,
                             totals.longest);
    return 0;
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
