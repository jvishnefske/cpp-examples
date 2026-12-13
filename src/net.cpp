// UDP over Boost.Asio. Every socket operation runs on the socket's own strand.
#include "weave/net.hpp"

#include "strand.hpp"

#include <boost/asio/bind_executor.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>

#include <array>
#include <stdexcept>
#include <system_error>

namespace weave::net::detail {

namespace asio = boost::asio;
using udp = asio::ip::udp;
using weave::detail::CallbackAwaiter;
using weave::detail::Unit;

namespace {

udp::endpoint parse(const Endpoint &endpoint) {
    boost::system::error_code ec;
    const auto address = asio::ip::make_address(endpoint.address, ec);
    if (ec) {
        throw std::invalid_argument("weave::net: not an IP address: '" + endpoint.address + "'");
    }
    return {address, endpoint.port};
}

Endpoint to_endpoint(const udp::endpoint &endpoint) {
    return Endpoint{endpoint.address().to_string(), endpoint.port()};
}

std::exception_ptr to_exception(const boost::system::error_code &ec, const char *what) {
    return std::make_exception_ptr(std::system_error(std::error_code(ec), what));
}

bool means_closed(const boost::system::error_code &ec) noexcept {
    return ec == asio::error::operation_aborted || ec == asio::error::bad_descriptor;
}

struct ReceiveBuffer {
    std::array<std::byte, max_datagram> data{};
    udp::endpoint from;
};

} // namespace

class UdpImpl : public std::enable_shared_from_this<UdpImpl> {
  public:
    using ReceiveDone = CallbackAwaiter<std::optional<Datagram>>::Complete;
    using SendDone = CallbackAwaiter<Unit>::Complete;

    explicit UdpImpl(std::shared_ptr<weave::detail::StrandImpl> strand)
        : strand_(std::move(strand)), socket_(strand_->strand()) {}

    void bind(const udp::endpoint &local) {
        socket_.open(local.protocol());
        boost::system::error_code ec;
        socket_.bind(local, ec);
        if (ec) {
            throw std::system_error(std::error_code(ec), "weave::net: cannot bind UDP socket");
        }
        local_ = to_endpoint(socket_.local_endpoint());
    }

    [[nodiscard]] const Endpoint &local() const noexcept { return local_; }

    void start_receive(ReceiveDone done) {
        asio::post(strand_->strand(), [self = shared_from_this(), done = std::move(done)]() mutable {
            self->receive_now(std::move(done));
        });
    }

    void start_send(const udp::endpoint &to, std::vector<std::byte> payload, SendDone done) {
        auto owned = std::make_shared<std::vector<std::byte>>(std::move(payload));
        asio::post(strand_->strand(), [self = shared_from_this(), to, owned, done = std::move(done)]() mutable {
            if (!self->socket_.is_open()) {
                done(std::make_exception_ptr(Stopped("weave::net: send on a closed socket")));
                return;
            }
            self->socket_.async_send_to(
                asio::buffer(*owned), to,
                asio::bind_executor(
                    self->strand_->strand(),
                    [self, owned, done = std::move(done)](const boost::system::error_code &ec, std::size_t) mutable {
                        if (ec) {
                            done(to_exception(ec, "weave::net: send failed"));
                        } else {
                            done(Unit{});
                        }
                    }));
        });
    }

    void close() {
        asio::post(strand_->strand(), [self = shared_from_this()] { self->close_now(); });
    }

  private:
    void receive_now(ReceiveDone done) {
        if (!socket_.is_open()) {
            done(std::optional<Datagram>{});
            return;
        }
        auto buffer = std::make_shared<ReceiveBuffer>();
        socket_.async_receive_from(
            asio::buffer(buffer->data), buffer->from,
            asio::bind_executor(strand_->strand(), [self = shared_from_this(), buffer, done = std::move(done)](
                                                       const boost::system::error_code &ec, std::size_t size) mutable {
                if (ec == asio::error::connection_refused) {
                    // An earlier send drew an ICMP "port unreachable"; keep listening.
                    self->receive_now(std::move(done));
                } else if (means_closed(ec)) {
                    done(std::optional<Datagram>{});
                } else if (ec) {
                    done(to_exception(ec, "weave::net: receive failed"));
                } else {
                    const auto bytes = std::span(buffer->data).first(size);
                    done(std::optional<Datagram>{
                        Datagram{to_endpoint(buffer->from), std::vector<std::byte>(bytes.begin(), bytes.end())}});
                }
            }));
    }

    void close_now() noexcept {
        boost::system::error_code ec;
        socket_.close(ec);
        if (ec) {
            strand_->core().report(to_exception(ec, "weave::net: close failed"));
        }
    }

    std::shared_ptr<weave::detail::StrandImpl> strand_;
    udp::socket socket_;
    Endpoint local_;
};

Task<std::optional<Datagram>> receive(std::shared_ptr<UdpImpl> socket) {
    co_return co_await CallbackAwaiter<std::optional<Datagram>>(
        [socket](UdpImpl::ReceiveDone done) mutable { socket->start_receive(std::move(done)); });
}

Task<void> send_to(std::shared_ptr<UdpImpl> socket, Endpoint to, std::vector<std::byte> payload) {
    const udp::endpoint destination = parse(to);
    co_await CallbackAwaiter<Unit>([socket, destination, payload = std::move(payload)](UdpImpl::SendDone done) mutable {
        socket->start_send(destination, std::move(payload), std::move(done));
    });
}

} // namespace weave::net::detail

namespace weave::net {

UdpSocket UdpSocket::bind(const Runtime &runtime, const Endpoint &local) {
    auto impl = std::make_shared<detail::UdpImpl>(weave::detail::StrandImpl::of(runtime.executor().fork()));
    impl->bind(detail::parse(local));
    return UdpSocket(std::move(impl));
}

Endpoint UdpSocket::local_endpoint() const { return impl_->local(); }

void UdpSocket::close() const { impl_->close(); }

} // namespace weave::net
