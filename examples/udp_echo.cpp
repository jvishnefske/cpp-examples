// Request/response over UDP. Requests and responses are described structs,
// encoded with weave's binary serdes. The server is a Flow over incoming
// datagrams: decode, answer, send back. A malformed datagram gets an error
// reply; it can never crash the server.
//
// Replaces the old UDPServer2 and UDPSocketServer examples.
#include "weave/weave.hpp"

#include <cstdint>
#include <exception>
#include <format>
#include <iostream>
#include <string>
#include <variant>

namespace {
namespace proto {

struct Add {
    std::int64_t a{};
    std::int64_t b{};
};
constexpr auto weave_fields(weave::Type<Add>) {
    return weave::fields(weave::field("a", &Add::a), weave::field("b", &Add::b));
}

struct Shout {
    std::string text;
};
constexpr auto weave_fields(weave::Type<Shout>) { return weave::fields(weave::field("text", &Shout::text)); }

struct Request {
    std::uint32_t id{};
    std::variant<Add, Shout> op;
};
constexpr auto weave_fields(weave::Type<Request>) {
    return weave::fields(weave::field("id", &Request::id), weave::field("op", &Request::op));
}

struct Failure {
    std::string reason;
};
constexpr auto weave_fields(weave::Type<Failure>) { return weave::fields(weave::field("reason", &Failure::reason)); }

struct Response {
    std::uint32_t id{};
    std::variant<std::int64_t, std::string, Failure> result;
};
constexpr auto weave_fields(weave::Type<Response>) {
    return weave::fields(weave::field("id", &Response::id), weave::field("result", &Response::result));
}

} // namespace proto
} // namespace

namespace {

using weave::net::Datagram;
using weave::net::Endpoint;
using weave::net::UdpSocket;

proto::Response answer(const weave::Result<proto::Request> &request) {
    if (!request.ok()) {
        return proto::Response{0, proto::Failure{std::format("bad request at byte {}: {}", request.error().offset,
                                                             request.error().message)}};
    }
    const proto::Request &r = request.value();
    return std::visit(weave::overloaded{
                          [&r](const proto::Add &add) { return proto::Response{r.id, add.a + add.b}; },
                          [&r](const proto::Shout &s) {
                              std::string loud = s.text;
                              for (char &c : loud) {
                                  c = (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
                              }
                              return proto::Response{r.id, loud + "!"};
                          },
                      },
                      r.op);
}

weave::Task<void> respond(UdpSocket socket, Datagram datagram) {
    const auto reply = answer(weave::decode<proto::Request>(datagram.payload));
    co_await socket.send_to(datagram.from, weave::encode(reply));
}

/// Serve until the socket is closed.
weave::Task<void> serve(UdpSocket socket) {
    co_await socket.datagrams().for_each([socket](Datagram datagram) { return respond(socket, std::move(datagram)); });
}

weave::Task<proto::Response> ask(UdpSocket client, Endpoint server, std::vector<std::byte> payload) {
    co_await client.send_to(server, std::move(payload));
    auto reply = co_await client.receive();
    if (!reply) {
        throw weave::Stopped("client socket closed");
    }
    co_return weave::decode<proto::Response>(reply->payload).value();
}

weave::Task<int> run(UdpSocket server, UdpSocket client) {
    auto serving = weave::start(serve(server));
    const Endpoint where = server.local_endpoint();

    const auto sum = co_await ask(client, where, weave::encode(proto::Request{1, proto::Add{40, 2}}));
    const auto loud = co_await ask(client, where, weave::encode(proto::Request{2, proto::Shout{"hello"}}));
    const auto junk = co_await ask(client, where, {std::byte{0x01}, std::byte{0x07}});

    std::cout << std::format("request 1 -> {}\n", weave::to_text(sum));
    std::cout << std::format("request 2 -> {}\n", weave::to_text(loud));
    std::cout << std::format("junk      -> {}\n", weave::to_text(junk));

    server.close();
    client.close();
    co_await std::move(serving);

    const bool ok = std::get<std::int64_t>(sum.result) == 42 && std::get<std::string>(loud.result) == "HELLO!" &&
                    std::holds_alternative<proto::Failure>(junk.result);
    co_return ok ? 0 : 1;
}

} // namespace

namespace {

int program() {
    weave::Runtime runtime;
    auto server = UdpSocket::bind(runtime, {"127.0.0.1", 0});
    auto client = UdpSocket::bind(runtime, {"127.0.0.1", 0});
    return runtime.block_on(run(server, client));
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
