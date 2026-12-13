#include "weave/function.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <functional>
#include <memory>
#include <string>

TEST_CASE("Function calls a small lambda") {
    int base = 40;
    weave::Function<int(int)> add = [base](int x) { return base + x; };
    REQUIRE(add);
    REQUIRE(add(2) == 42);
}

TEST_CASE("Function stores a large callable on the heap") {
    std::array<int, 64> big{};
    big[63] = 7;
    weave::Function<int()> f = [big] { return big[63]; };
    REQUIRE(f() == 7);
    weave::Function<int()> moved = std::move(f);
    REQUIRE(moved() == 7);
}

TEST_CASE("Function accepts move-only callables") {
    auto owned = std::make_unique<std::string>("owned");
    weave::Function<std::string()> f = [p = std::move(owned)] { return *p; };
    weave::Function<std::string()> g;
    g = std::move(f);
    REQUIRE(g() == "owned");
}

TEST_CASE("Function destroys what it holds exactly once") {
    auto counter = std::make_shared<int>(0);
    {
        weave::Function<void()> f = [counter] { ++*counter; };
        f();
        weave::Function<void()> g = std::move(f);
        g();
    }
    REQUIRE(*counter == 2);
    REQUIRE(counter.use_count() == 1);
}

TEST_CASE("an empty Function throws when called") {
    weave::Function<void()> f;
    REQUIRE_FALSE(f);
    REQUIRE_THROWS_AS(f(), std::bad_function_call);
}
