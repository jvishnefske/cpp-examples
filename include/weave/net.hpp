// weave::net - UDP sockets as awaitables and as a Flow.
//
//   auto socket = weave::net::UdpSocket::bind(runtime, {"127.0.0.1", 0});
//   while (auto datagram = co_await socket.receive()) {
//       co_await socket.send_to(datagram->from, datagram->payload);
//   }
//
// The socket is a cheap, copyable handle; copies refer to one socket. close()
// ends it: a receive in progress then finishes with std::nullopt. The socket is
// also closed once the last handle is gone and nothing is in progress. Close
// every socket that is still receiving before the Runtime ends.
#pragma once

#include "weave/flow.hpp"
#include "weave/runtime.hpp"
#include "weave/task.hpp"
#include "weave/value.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace weave::net {

/// An IPv4 or IPv6 address in text form and a port.
struct Endpoint {
    std::string address;
    std::uint16_t port = 0;
    friend bool operator==(const Endpoint &, const Endpoint &) = default;
};

struct Datagram {
    Endpoint from;
    std::vector<std::byte> payload;
};

/// Largest payload one receive returns; longer datagrams are cut to this size.
inline constexpr std::size_t max_datagram = 65507;

namespace detail {
class UdpImpl;
Task<std::optional<Datagram>> receive(std::shared_ptr<UdpImpl> socket);
Task<void> send_to(std::shared_ptr<UdpImpl> socket, Endpoint to, std::vector<std::byte> payload);
} // namespace detail

class UdpSocket {
  public:
    /// Open a socket bound to `local` (port 0 picks a free port). Throws
    /// std::invalid_argument for a malformed address and std::system_error if
    /// the address cannot be bound.
    static UdpSocket bind(const Runtime &runtime, const Endpoint &local);

    /// The address and port actually bound.
    [[nodiscard]] Endpoint local_endpoint() const;

    /// The next datagram, or std::nullopt once the socket is closed.
    [[nodiscard]] Task<std::optional<Datagram>> receive() const { return detail::receive(impl_); }

    /// Send one datagram. Throws std::invalid_argument for a malformed address
    /// and std::system_error if the send fails.
    [[nodiscard]] Task<void> send_to(Endpoint to, std::vector<std::byte> payload) const {
        return detail::send_to(impl_, std::move(to), std::move(payload));
    }

    void close() const;

    /// Every datagram until the socket closes, stamped with its arrival time.
    [[nodiscard]] Flow<Datagram> datagrams() const {
        return Flow<Datagram>::generate([impl = impl_] { return detail::receive(impl); });
    }

  private:
    explicit UdpSocket(std::shared_ptr<detail::UdpImpl> impl) noexcept : impl_(std::move(impl)) {}
    std::shared_ptr<detail::UdpImpl> impl_;
};

} // namespace weave::net
