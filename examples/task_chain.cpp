// Coroutines that call coroutines: each step is an ordinary function that
// returns weave::Task<T>. Errors are exceptions and travel up the chain.
// Parameters are taken by value, so every step owns what it works on.
//
// Replaces the old chainablePromise example.
#include "weave/weave.hpp"

#include <charconv>
#include <chrono>
#include <exception>
#include <format>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace std::chrono_literals;

// Pretend to fetch a record from somewhere slow.
weave::Task<std::string> fetch(int id) {
    co_await weave::sleep_for(1ms);
    if (id < 0) {
        throw std::invalid_argument("no record " + std::to_string(id));
    }
    co_return "record-" + std::to_string(id * 7);
}

weave::Task<int> parse(std::string record) {
    const auto dash = record.find('-');
    int value = 0;
    const auto [end, ec] = std::from_chars(record.data() + dash + 1, record.data() + record.size(), value);
    if (ec != std::errc{} || end != record.data() + record.size()) {
        throw std::runtime_error("bad record: " + record);
    }
    co_return value;
}

weave::Task<int> lookup(int id) { co_return co_await parse(co_await fetch(id)); }

weave::Task<int> run() {
    // Sequential: one after another.
    int sum = 0;
    for (int id = 1; id <= 3; ++id) {
        sum += co_await lookup(id);
    }

    // Concurrent: all at once, results in input order.
    std::vector<weave::Task<int>> many;
    for (int id = 1; id <= 3; ++id) {
        many.push_back(lookup(id));
    }
    const auto all = co_await weave::when_all(std::move(many));

    // Errors are exceptions.
    std::string error;
    try {
        (void)co_await lookup(-1);
    } catch (const std::invalid_argument &e) {
        error = e.what();
    }

    std::cout << std::format("sum {}, concurrent {} {} {}, error \"{}\"\n", sum, all[0], all[1], all[2], error);
    co_return (sum == 42 && all == std::vector<int>{7, 14, 21} && error == "no record -1") ? 0 : 1;
}

} // namespace

namespace {

int program() {
    weave::Runtime runtime;
    return runtime.block_on(run());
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
