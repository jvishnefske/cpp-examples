// weave::io - standard input as a Flow.
#pragma once

#include "weave/flow.hpp"

#include <cstddef>
#include <optional>
#include <string>

namespace weave::io {

/// Read one line from standard input without its newline, or std::nullopt at
/// end of input. A line longer than `max_length` is cut to that length and the
/// rest of it is skipped. Blocks the calling thread: call it through offload().
std::optional<std::string> read_line(std::size_t max_length);

/// True when standard input is an interactive terminal.
bool stdin_is_terminal() noexcept;

/// Every line of standard input, stamped with the time it arrived. Reading
/// happens on the thread pool, so no strand is blocked while waiting.
inline Flow<std::string> stdin_lines(std::size_t max_length = 4096) {
    return Flow<std::string>::generate(
        [max_length] { return offload([max_length] { return read_line(max_length); }); });
}

} // namespace weave::io
