// The compile firewall: including the whole public API must not pull in Boost.
#include "weave/weave.hpp"

#if defined(BOOST_VERSION) || defined(BOOST_ASIO_VERSION) || defined(BOOST_CONFIG_HPP)
#error "a public weave header included Boost"
#endif

#include <catch2/catch_test_macros.hpp>

TEST_CASE("public headers do not include Boost") { SUCCEED("checked at compile time"); }

TEST_CASE("Value rejects types that do not own their data") {
    STATIC_REQUIRE(weave::Value<int>);
    STATIC_REQUIRE(weave::Value<std::string>);
    STATIC_REQUIRE(weave::Value<std::vector<int>>);
    STATIC_REQUIRE_FALSE(weave::Value<int *>);
    STATIC_REQUIRE_FALSE(weave::Value<int &>);
    STATIC_REQUIRE_FALSE(weave::Value<const int>);
    STATIC_REQUIRE_FALSE(weave::Value<std::string_view>);
    STATIC_REQUIRE_FALSE(weave::Value<std::span<int>>);
}
