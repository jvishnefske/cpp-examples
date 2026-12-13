// Who owns what, without thinking about memory:
//
//  * A coroutine owns its parameters. Pass by value; weave::Task<T> refuses T
//    that is a pointer, reference, string_view or span, so a coroutine cannot
//    return something that dangles.
//  * An actor owns its state. It is created with the actor and destroyed
//    after the last Address is dropped and the mailbox has drained.
//  * A Flow owns copies of its stage functions; each run gets its own.
//
// The lines marked "does not compile" show the mistakes weave turns into
// compile errors. Remove the comment markers to see the messages.
//
// Replaces the old raii example.
#include "weave/weave.hpp"

#include <exception>
#include <format>
#include <iostream>
#include <memory>
#include <string>
#include <utility>

namespace {

/// Prints when it is created and destroyed, so the output shows lifetimes.
class Resource {
  public:
    explicit Resource(std::string name) : name_(std::move(name)) { std::cout << std::format("  open {}\n", name_); }
    Resource(Resource &&other) noexcept : name_(std::exchange(other.name_, {})) {}
    Resource &operator=(Resource &&) = delete;
    Resource(const Resource &) = delete;
    Resource &operator=(const Resource &) = delete;
    ~Resource() {
        if (!name_.empty()) {
            std::cout << std::format("  close {}\n", name_);
        }
    }
    [[nodiscard]] const std::string &name() const noexcept { return name_; }

  private:
    std::string name_;
};

// Fine: the coroutine owns `text` for as long as it runs.
weave::Task<std::size_t> count_words(std::string text) {
    co_await weave::yield();
    std::size_t words = 0;
    bool in_word = false;
    for (const char c : text) {
        const bool letter = c != ' ';
        words += (letter && !in_word) ? 1 : 0;
        in_word = letter;
    }
    co_return words;
}

// does not compile: a Task cannot hand back a view into its own frame.
// weave::Task<std::string_view> first_word(std::string text) { co_return std::string_view(text).substr(0, 3); }

// does not compile: a Flow stage must produce owning values.
// auto views = weave::Flow<std::string>::from({"a"}).map([](std::string s) { return std::string_view(s); });

struct Log {
    std::unique_ptr<Resource> file = std::make_unique<Resource>("log file");
    int lines = 0;
};

int write_line(Log &log, const std::string &line) {
    ++log.lines;
    std::cout << std::format("  {} <- {}\n", log.file->name(), line);
    return log.lines;
}

weave::Task<int> run() {
    std::cout << std::format("words: {}\n", co_await count_words("the quick brown fox"));

    int lines = 0;
    {
        auto log = weave::spawn<std::string>(Log{}, write_line);
        (void)co_await log.send("first");
        lines = co_await log.call("second");
        std::cout << "dropping the last address...\n";
    }
    // The log's state (and its file) is closed by the actor once it drains;
    // the runtime waits for that before it is destroyed.
    co_return lines == 2 ? 0 : 1;
}

} // namespace

namespace {

int program() {
    int status = 1;
    {
        weave::Runtime runtime;
        status = runtime.block_on(run());
        runtime.wait_idle();
        std::cout << "runtime idle: every actor has finished\n";
    }
    return status;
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
