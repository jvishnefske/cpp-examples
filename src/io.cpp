#include "weave/io.hpp"

#include <cstdio>
#include <unistd.h>

namespace weave::io {

std::optional<std::string> read_line(std::size_t max_length) {
    std::string line;
    bool any = false;
    for (int c = std::getchar(); c != EOF; c = std::getchar()) {
        any = true;
        if (c == '\n') {
            return line;
        }
        if (line.size() < max_length) {
            line.push_back(static_cast<char>(c));
        }
    }
    if (any) {
        return line;
    }
    return std::nullopt;
}

bool stdin_is_terminal() noexcept { return ::isatty(STDIN_FILENO) == 1; }

} // namespace weave::io
