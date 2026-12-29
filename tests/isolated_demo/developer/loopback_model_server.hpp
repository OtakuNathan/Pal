#pragma once
#include "fixture_worker.hpp"
#include "../../../src/detail/notification.hpp"
#include <arpa/inet.h>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <lease/lease.hpp>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace fixture {
// Tiny single-process loopback HTTP/1.1 fixture server (no external network).

inline std::optional<std::string> read_fixture_request(int fd) {
    std::string raw;
    char buf[4096];
    std::size_t header_end = std::string::npos;
    std::size_t content_len = 0;
    bool chunked = false;
    bool sent_continue = false;
    for (;;) {
        pollfd pfd{fd, POLLIN, 0};
        if (::poll(&pfd, 1, 5000) <= 0)
            break;
        ssize_t got = ::recv(fd, buf, sizeof(buf), 0);
        if (got <= 0)
            break;
        raw.append(buf, static_cast<std::size_t>(got));
        if (header_end == std::string::npos) {
            header_end = raw.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                auto headers = raw.substr(0, header_end);
                for (std::size_t i = 0; i < headers.size(); ++i)
                    if (headers[i] >= 'A' && headers[i] <= 'Z')
                        headers[i] = static_cast<char>(headers[i] - 'A' + 'a');
                if (headers.find("expect: 100-continue") != std::string::npos && !sent_continue) {
                    constexpr char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
                    (void)::send(fd, cont, sizeof(cont) - 1, MSG_NOSIGNAL);
                    sent_continue = true;
                }
                if (headers.find("transfer-encoding: chunked") != std::string::npos)
                    chunked = true;
                else if (auto pos = headers.find("content-length:"); pos != std::string::npos) {
                    content_len = static_cast<std::size_t>(
                        std::strtoull(headers.c_str() + pos + 15, nullptr, 10));
                }
            }
        }
        if (header_end != std::string::npos) {
            if (chunked) {
                if (raw.find("0\r\n\r\n", header_end + 4) != std::string::npos)
                    break;
            } else if (raw.size() >= header_end + 4 + content_len) {
                break;
            }
        }
    }
    if (header_end == std::string::npos)
        return {};
    std::string body;
    if (chunked) {
        std::size_t pos = header_end + 4;
        while (pos < raw.size()) {
            auto crlf = raw.find("\r\n", pos);
            if (crlf == std::string::npos)
                break;
            auto size_hex = raw.substr(pos, crlf - pos);
            auto chunk_size =
                static_cast<std::size_t>(std::strtoull(size_hex.c_str(), nullptr, 16));
            pos = crlf + 2;
            if (chunk_size == 0)
                break;
            if (pos + chunk_size > raw.size())
                break;
            body.append(raw, pos, chunk_size);
            pos += chunk_size + 2;
        }
    } else {
        body.assign(raw.substr(header_end + 4, content_len));
    }

    return body;
}
inline void send_fixture_reply(int fd, std::string reply_body) {
    std::string response =
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
        std::to_string(reply_body.size()) + "\r\n\r\n" + reply_body;
    std::size_t sent = 0;
    while (sent < response.size()) {
        ssize_t n = ::send(fd, response.data() + sent, response.size() - sent, MSG_NOSIGNAL);
        if (n <= 0)
            break;
        sent += static_cast<std::size_t>(n);
    }
}

template <class Handler> class LoopbackModelServer {
    static void require(bool ok) {
        if (!ok)
            std::abort();
    }

    struct Session {
        int listen_fd_ = -1;
        Handler handler_;
        unsigned rounds{};
        explicit Session(Handler handler) : handler_(pal::native_v1::transfer::move(handler)) {}
        void serve(lease::access::shared_access<pal::native_v1::detail::Notification const,
                                                lease::access::shared>
                       stop) {
            while (!stop->sent()) {
                pollfd pfd{listen_fd_, POLLIN, 0};
                int ready = ::poll(&pfd, 1, 50);
                if (ready <= 0 || stop->sent())
                    continue;
                int fd = ::accept(listen_fd_, nullptr, nullptr);
                if (fd < 0)
                    continue;
                if (auto body = read_fixture_request(fd))
                    send_fixture_reply(
                        fd, handler_(++rounds, pal::native_v1::transfer::move(body).value()));
                ::close(fd);
            }
        }
    };
    struct Serve {
        lease::access::exclusive_access<Session, lease::access::shared> socket;
        lease::access::shared_access<pal::native_v1::detail::Notification const,
                                     lease::access::shared>
            stop;
        void operator()() noexcept {
            socket->serve(stop);
        }
    };
    Session session_;
    std::uint16_t port_{};
    pal::native_v1::detail::Notification stop_;
    std::optional<fixture::Worker<Serve>> worker_;

  public:
    explicit LoopbackModelServer(Handler handler)
        : session_(pal::native_v1::transfer::move(handler)) {
        session_.listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        require(session_.listen_fd_ >= 0);
        int opt = 1;
        require(
            (::setsockopt(session_.listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == 0));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        auto address = std::bit_cast<sockaddr>(addr);
        require((::bind(session_.listen_fd_, &address, sizeof(address)) == 0));
        socklen_t len = sizeof(addr);
        require((::getsockname(session_.listen_fd_, &address, &len) == 0));
        require(len == sizeof(addr));
        port_ = ntohs(std::bit_cast<sockaddr_in>(address).sin_port);
        require((::listen(session_.listen_fd_, 16) == 0));

        worker_.emplace(Serve{lease::access::make_rw<lease::access::shared>(session_),
                              lease::access::make_ro<lease::access::shared>(std::as_const(stop_))});
    }
    // Only the accept loop uses the descriptor until join. It polls at most
    // 50 ms when idle. The handler owns its request count and prefix.
    unsigned finish() {
        stop_.notify();
        worker_.reset();
        return session_.rounds;
    }
    // A test may inspect its handler's evidence only after the worker joins.
    template <auto Field> auto observation() {
        finish();
        return session_.handler_.*Field;
    }
    ~LoopbackModelServer() {
        finish();
        require(::close(session_.listen_fd_) == 0);
    }
    std::string url() const {
        return "http://127.0.0.1:" + std::to_string(port_) + "/v1";
    }
};

}
