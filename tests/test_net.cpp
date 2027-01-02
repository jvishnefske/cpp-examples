#include "weave/net.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <vector>

using weave::Task;
using weave::net::Endpoint;
using weave::net::UdpSocket;

namespace {

std::vector<std::byte> bytes_of(const std::string &s) {
    std::vector<std::byte> out;
    for (const char c : s) {
        out.push_back(static_cast<std::byte>(c));
    }
    return out;
}

std::string text_of(const std::vector<std::byte> &b) {
    std::string out;
    for (const std::byte x : b) {
        out.push_back(std::to_integer<char>(x));
    }
    return out;
}

Task<std::string> echo_once(UdpSocket server) {
    auto datagram = co_await server.receive();
    if (!datagram) {
        co_return std::string{};
    }
    co_await server.send_to(datagram->from, datagram->payload);
    co_return text_of(datagram->payload);
}

Task<std::string> ask(UdpSocket client, Endpoint server, std::string message) {
    co_await client.send_to(server, bytes_of(message));
    auto reply = co_await client.receive();
    co_return reply ? text_of(reply->payload) : std::string{};
}

} // namespace

TEST_CASE("UDP echo over loopback") {
    weave::Runtime rt({.threads = 2});
    auto server = UdpSocket::bind(rt, {"127.0.0.1", 0});
    auto client = UdpSocket::bind(rt, {"127.0.0.1", 0});
    REQUIRE(server.local_endpoint().port != 0);

    std::vector<Task<std::string>> both;
    both.push_back(echo_once(server));
    both.push_back(ask(client, server.local_endpoint(), "ping"));
    const auto results = rt.block_on(weave::when_all(std::move(both)));
    REQUIRE(results[0] == "ping");
    REQUIRE(results[1] == "ping");
    server.close();
    client.close();
}

TEST_CASE("close ends a pending receive") {
    weave::Runtime rt({.threads = 2});
    auto socket = UdpSocket::bind(rt, {"127.0.0.1", 0});
    auto wait_then_close = [](UdpSocket s) -> Task<bool> {
        std::vector<Task<bool>> both;
        both.push_back([](UdpSocket r) -> Task<bool> { co_return !(co_await r.receive()).has_value(); }(s));
        both.push_back([](UdpSocket c) -> Task<bool> {
            co_await weave::sleep_for(std::chrono::milliseconds{5});
            c.close();
            co_return true;
        }(s));
        const auto results = co_await weave::when_all(std::move(both));
        co_return results[0];
    };
    REQUIRE(rt.block_on(wait_then_close(socket)));
}

TEST_CASE("malformed addresses are rejected") {
    weave::Runtime rt({.threads = 1});
    REQUIRE_THROWS_AS(UdpSocket::bind(rt, {"not an address", 0}), std::invalid_argument);
}
