#pragma once
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <pal_native/sidecar.hpp>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
namespace tg {
namespace api = pal::native_v1::sidecar;
struct Socket {
    int fd = -1;
    explicit Socket(int n = -1) : fd(n) {}
    Socket(const Socket&) = delete;
    Socket(Socket&& o) noexcept : fd(std::exchange(o.fd, -1)) {}
    ~Socket() {
        if (fd >= 0)
            ::close(fd);
    }
    bool setup() const {
        if (fd < 0)
            return false;
        int flags = fcntl(fd, F_GETFL);
        return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 &&
               fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
    }
};
inline Socket receive_descriptor(uint64_t link) {
    char marker[32];
    iovec buffer{marker, sizeof marker};
    alignas(cmsghdr) unsigned char ancillary[CMSG_SPACE(sizeof(int))]{};
    msghdr msg{};
    msg.msg_iov = &buffer;
    msg.msg_iovlen = 1;
    msg.msg_control = ancillary;
    msg.msg_controllen = sizeof ancillary;
    auto n = recvmsg(4, &msg, MSG_DONTWAIT);
    if (n <= 0)
        return Socket{};
    auto* c = CMSG_FIRSTHDR(&msg);
    if (!c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS ||
        c->cmsg_len != CMSG_LEN(sizeof(int)))
        return Socket{};
    Socket received;
    std::memcpy(&received.fd, CMSG_DATA(c), sizeof(int));
    if (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC) ||
        std::string_view(marker, n) != std::to_string(link) || !received.setup())
        return Socket{};
    return received;
}
struct Out {
    api::w::bytes bytes;
    size_t at{};
    bool empty() const {
        return bytes.empty();
    }
    bool flush(int fd) {
        if (empty())
            return true;
        auto n = send(fd, bytes.data() + at, bytes.size() - at, 0);
        if (n < 0)
            return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
        if (!n)
            return false;
        at += n;
        if (at == bytes.size()) {
            bytes.clear();
            at = 0;
        }
        return true;
    }
};
struct Control {
    Socket socket{3};
    Out output;
    api::w::bytes buffer = api::w::bytes(api::rpc::header_size);
    size_t used{};
    uint64_t attachment{}, serial{};
    bool respond(const api::Request& q, bool ok, std::string data = {}) {
        api::w::bytes packet;
        if (output.bytes.size() > 2 * 1024 * 1024 ||
            api::respond(&packet, q.method, {q.attachment, q.serial, ok, std::move(data)}) !=
                api::w::errc::ok)
            return false;
        output.bytes.insert(output.bytes.end(), packet.begin(), packet.end());
        return true;
    }
    bool acquire(uint64_t ticket) {
        api::w::bytes packet;
        if (api::rpc::encode_request<api::Acquire>(packet, api::limits, attachment, ticket,
                                                   std::string("artifact.ingest.v1")) !=
            api::w::errc::ok)
            return false;
        output.bytes.insert(output.bytes.end(), packet.begin(), packet.end());
        return true;
    }
    bool read(auto&& accept) {
        auto n = recv(socket.fd, buffer.data() + used, buffer.size() - used, 0);
        if (n < 0)
            return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
        if (!n)
            return false;
        used += n;
        if (used != buffer.size())
            return true;
        if (used == api::rpc::header_size) {
            uint32_t length{};
            for (unsigned i = 0; i < 4; i++)
                length |= uint32_t(buffer[20 + i]) << (8 * i);
            if (!length || length > 1048704)
                return false;
            buffer.resize(used + length);
            return true;
        }
        auto frame = api::decode(api::w::view(buffer));
        used = 0;
        buffer.resize(api::rpc::header_size);
        if (!frame)
            return false;
        auto& q = frame.value;
        if (q.serial <= serial || (attachment && attachment != q.attachment))
            return false;
        serial = q.serial;
        if (!attachment) {
            if (q.method != api::Handshake::id || q.body != "telegram")
                return false;
            attachment = q.attachment;
            return respond(q, true, q.body);
        }
        return accept(q);
    }
};
} // namespace tg

namespace tg {
inline bool chunks(Out& output, uint64_t link, uint64_t serial, const std::string& bytes) {
    if (bytes.size() > 32 * 1024 * 1024 || output.bytes.size() + bytes.size() > 34 * 1024 * 1024)
        return false;
    constexpr size_t chunk = 524288;
    // One Portal serial per logical event, shared across fragments.
    for (size_t pos = 0; pos < bytes.size(); pos += chunk) {
        api::w::bytes packet;
        auto part = std::string(1, char(pos + chunk >= bytes.size())) + bytes.substr(pos, chunk);
        if (api::rpc::encode_request<api::Peer>(packet, api::limits, link, serial,
                                                std::move(part)) != api::w::errc::ok)
            return false;
        output.bytes.insert(output.bytes.end(), packet.begin(), packet.end());
    }
    return true;
}

struct Artifact {
    Socket socket;
    Out out;
    uint64_t link, serial{};
    api::w::bytes buffer = api::w::bytes(api::rpc::header_size);
    size_t used{};
    Artifact(Socket s, uint64_t id) : socket(std::move(s)), link(id) {}
    bool send(std::string body) {
        return out.empty() && chunks(out, link, ++serial, body);
    }
    bool receive(auto&& receipt) {
        auto n = recv(socket.fd, buffer.data() + used, buffer.size() - used, 0);
        if (n < 0)
            return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
        if (!n)
            return false;
        used += n;
        if (used != buffer.size())
            return true;
        if (used == api::rpc::header_size) {
            uint32_t size{};
            for (unsigned i = 0; i < 4; i++)
                size |= uint32_t(buffer[20 + i]) << (8 * i);
            if (!size || size > 65536)
                return false;
            buffer.resize(used + size);
            return true;
        }
        auto reply = api::read_reply(api::w::view(buffer), api::Peer::id);
        used = 0;
        buffer.resize(api::rpc::header_size);
        if (!reply || !reply.value.accepted || reply.value.attachment != link ||
            reply.value.serial != serial || reply.value.body.empty() ||
            reply.value.body.front() != 1)
            return false;
        return receipt(reply.value.body.substr(1));
    }
};
} // namespace tg
