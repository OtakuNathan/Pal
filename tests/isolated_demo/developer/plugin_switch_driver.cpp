#include "plugin_switch.hpp"
#include <pal_native/plugin_service.hpp>
namespace service = pal::native_v1::plugin_service;
namespace rpc = portal::typed_rpc;
#include <cassert>
#include <fstream>
#include <iterator>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace pal::native_v1::config::plugin_switch;
std::string read_surface(char const* path) {
    std::ifstream input(path);
    assert(input);
    return {std::istreambuf_iterator<char>(input), {}};
}
// Test-only private stream. Blocking I/O is confined to this standalone
// fixture so it can drive the same typed protocol without a resident.
struct PrivateStream {
    int fd;
    void send_frame(rpc::bytes const& frame) const {
        auto size = static_cast<std::uint32_t>(frame.size());
        assert(size && size == frame.size());
        assert(::write(fd, &size, sizeof size) == sizeof size);
        std::size_t offset = 0;
        while (offset < size) {
            auto n = ::write(fd, frame.data() + offset, size - offset);
            assert(n > 0);
            offset += n;
        }
    }
    rpc::bytes receive() const {
        std::uint32_t size{};
        auto n = ::recv(fd, &size, sizeof size, MSG_WAITALL);
        if (!n)
            return {};
        assert(n == sizeof size && size && size <= 2 * 1024 * 1024);
        rpc::bytes frame(size);
        assert(::recv(fd, frame.data(), size, MSG_WAITALL) == size);
        return frame;
    }
    void round_trip_into(rpc::bytes const& request, rpc::bytes& reply) const {
        send_frame(request);
        reply = receive();
    }
};
void private_attachment(std::string base, std::string payload) {
    int fd[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
    auto child = ::fork();
    assert(child >= 0);
    if (!child) {
        ::close(fd[0]);
        PrivateStream socket{fd[1]};
        auto endpoint =
            service::bind_control({7, "remote", std::move(payload)}, [] { return false; });
        auto server = std::get<rpc::router>(std::move(endpoint));
        for (int i = 0; i < 2; ++i) {
            auto request = socket.receive();
            rpc::bytes response;
            assert(server.dispatch_into(request, response) == portal::wire::errc::ok);
            socket.send_frame(response);
        }
        // Simulate a dead provider after submission of the next probe.
        assert(!socket.receive().empty());
        ::close(fd[1]);
        ::_exit(0);
    }
    ::close(fd[1]);
    PrivateStream socket{fd[0]};
    rpc::workspace buffers;
    auto description = rpc::call<service::Describe>(socket, buffers, {});
    assert(description);
    Slot slot(std::get<Surface>(Surface::read(std::move(base))));
    auto ticket = std::get<Ticket>(slot.prepare({0, 7, "remote"}, std::move(description.value)));
    assert(slot.idle({0, ticket, false}) == Code::ok && slot.commit(ticket) == Code::ok);
    auto restore = std::get<Ticket>(slot.restore(ticket));
    auto response = rpc::call<service::ProbeIdle>(socket, buffers, {}, restore);
    assert(response && slot.idle(response.value) == Code::ok);
    assert(slot.reject(restore) == Code::ok);
    auto lost = std::get<Ticket>(slot.restore(ticket));
    assert(!rpc::call<service::ProbeIdle>(socket, buffers, {}, lost));
    assert(slot.commit(lost) == Code::illegal && !slot.admits(ticket));
    assert(slot.reject(lost) == Code::ok && slot.binding().generation == ticket);
    ::close(fd[0]);
    int status{};
    assert(::waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
int main(int argc, char** argv) {
    assert(argc == 2 || argc == 3);
    auto base = read_surface(argv[1]);
    auto payload = argc == 3 ? read_surface(argv[2]) : base;
    private_attachment(base, payload);
    assert(std::holds_alternative<portal::wire::errc>(
        service::bind_control({87, "remote", payload}, {})));
    auto old = service::bind_control({87, "remote", payload}, [] { return false; });
    auto active = service::bind_control({88, "remote", payload}, [] { return true; });
    rpc::loopback_transport channel(std::get<rpc::router>(old));
    rpc::loopback_transport current(std::get<rpc::router>(active));
    rpc::workspace buffers;
    auto description = rpc::call<service::Describe>(channel, buffers, {});
    assert(description && description.value.provider == "remote" &&
           description.value.attachment == 87);
    payload = description.value.direct;
    using WrongRevision =
        rpc::method<service::Describe::id, 2, portal::wire::record<service::Description>>;
    assert(!rpc::call<WrongRevision>(channel, buffers, {}));
    auto contract = Surface::read(base);
    assert(std::holds_alternative<Surface>(contract));
    for (auto bad : {"", "[]", "[{}]", "null", "{", "[1]"})
        assert(std::get<Code>(Surface::read(bad)) == Code::invalid);
    Slot slot(std::get<Surface>(std::move(contract)));
    assert(slot.admits(0));
    assert(std::get<Code>(slot.prepare({0, 85, "untrusted"}, description.value)) ==
           Code::unauthorized);
    assert(std::get<Code>(slot.prepare({0, 85, "remote"}, {85, "remote", "[]"})) ==
           Code::incompatible);
    assert(std::get<Code>(slot.prepare({0, 86, "remote"}, description.value)) == Code::stale);
    auto first = std::get<Ticket>(slot.prepare({0, 87, "remote"}, description.value));
    assert(!slot.admits(0) && slot.commit(first) == Code::illegal);
    assert(slot.idle({0, first, true}) == Code::busy && slot.admits(0));
    assert(std::get<Code>(slot.prepare({0, 87, "remote"}, description.value)) == Code::stale);
    auto second = std::get<Ticket>(slot.prepare({0, 88, "remote"}, {88, "remote", payload}));
    assert(slot.idle({0, first, false}) == Code::stale && !slot.admits(0));
    assert(slot.idle({0, second, false}) == Code::ok);
    assert(slot.commit(first) == Code::stale);
    assert(slot.commit(second) == Code::ok && slot.admits(second));
    assert(slot.binding().provider == "remote" && slot.binding().attachment == 88);
    assert(std::get<Code>(slot.prepare({second, 89, "another"}, {89, "another", payload})) ==
           Code::conflict);
    auto third = std::get<Ticket>(slot.prepare({second, 90, "remote"}, {90, "remote", payload}));
    assert(slot.idle({90, third, false}) == Code::stale);
    assert(slot.idle({88, third, false}) == Code::ok && slot.reject(third) == Code::ok);
    assert(slot.admits(second) && slot.binding().attachment == 88);
    auto fourth = std::get<Ticket>(slot.restore(second));
    auto stale = rpc::call<service::ProbeIdle>(channel, buffers, {}, fourth);
    assert(stale && !stale.value.busy && slot.idle(stale.value) == Code::stale);
    auto probe = rpc::call<service::ProbeIdle>(current, buffers, {}, fourth);
    assert(probe && slot.idle(probe.value) == Code::busy && slot.admits(second));
    auto fifth = std::get<Ticket>(slot.restore(second));
    assert(slot.idle({88, fifth, false}) == Code::ok && slot.commit(fifth) == Code::ok);
    assert(slot.binding().provider.empty() && slot.admits(fifth) && !slot.admits(second));
}
