#include "socket_owner.hpp"
#include "socket_awaitable.hpp"
#include "pal_native/static_flow.hpp"
#include <flow/flow.h>
#include <cstdlib>
#include <iostream>
#include <source_location>

namespace m = pal::native_v1::model;
namespace ws = pal::native_v1::ws;
namespace http = pal::native_v1::http;
void check(bool value, std::source_location loc = std::source_location::current()) {
    if (!value) {
        std::cerr << "model socket owner failed at " << loc.line() << "\n";
        std::abort();
    }
}
struct Receipt final : ws::Receiver {
    std::optional<ws::Result> value;
    void resume(ws::Result result) noexcept override {
        check(!value);
        value.emplace(std::move(result));
    }
};
ws::Result join(uv_loop_t* loop, std::shared_ptr<Receipt> receipt) {
    while (!receipt->value)
        check(uv_run(loop, UV_RUN_ONCE) != 0 || receipt->value.has_value());
    return std::move(*receipt->value);
}
ws::Result run(uv_loop_t* loop, m::SocketIo* socket, ws::Action action) {
    using namespace flux_foundry;
    struct Completion {
        using value_type = result_t<ws::Result, ws::WaitFailure>;
        std::shared_ptr<Receipt> receipt;
        void emplace(value_type&& value) noexcept {
            check(value.has_value());
            receipt->resume(std::move(value).value());
        }
    };
    static const auto blueprint = make_blueprint<m::SocketCommand, ws::WaitFailure>() |
                                  pal::native_v1::ff_static::await_inline<m::SocketAwaitable>() |
                                  end();
    auto receipt = std::make_shared<Receipt>();
    make_runner_view(blueprint, Completion{receipt})(
        m::SocketCommand{lease::access::make_rw(*socket), std::move(action)});
    return join(loop, std::move(receipt));
}
int main(int argc, char** argv) {
    check(argc == 2 || argc == 3);
    bool no_network = argc == 2;
    uv_loop_t loop;
    check(uv_loop_init(&loop) == 0);
    auto pool = flux_foundry::make_lite_ptr<m::HostSocketPool>(&loop, 1);
    m::HostWebSocket factory(pool, http::ProxyPolicy::direct, {});
    ws::Connect cfg;
    cfg.url = no_network ? "ws://127.0.0.1:9/unused" : argv[2];
    cfg.headers.push_back({"X-Arbitrary", "one"});
    auto opened = factory.stage(cfg);
    check(std::holds_alternative<std::unique_ptr<m::SocketIo>>(opened));
    auto socket = std::move(std::get<0>(opened));
    auto refused = factory.stage(cfg);
    check(std::get<ws::InitFailure>(refused).code == ws::InitCode::capacity);
    std::thread wrong([&] {
        check(std::get<ws::InitFailure>(factory.stage(cfg)).code == ws::InitCode::wrong_owner);
        check(socket->submit(ws::Probe{},
                             ws::ReceiverPin::callback(
                                 [target = std::make_shared<Receipt>()](auto reply) noexcept {
                                     target->resume(std::move(reply));
                                 })) == ws::Admission::closed);
    });
    wrong.join();
    if (!no_network) {
        check(std::holds_alternative<ws::Opened>(run(&loop, socket.get(), ws::Open{})));
        check(std::holds_alternative<ws::Sent>(
            run(&loop, socket.get(), ws::Send{{ws::MessageKind::text, "hello"}, 1000})));
        auto response = run(&loop, socket.get(), ws::Receive{1000});
        check(std::get<ws::Message>(response).bytes == "world");
    }
    auto pending = std::make_shared<Receipt>();
    check(socket->submit(no_network ? ws::Action(ws::Open{}) : ws::Action(ws::Receive{3000}),
                         ws::ReceiverPin::callback([target = pending](auto reply) noexcept {
                             target->resume(std::move(reply));
                         })) == ws::Admission::queued);
    if (!no_network) {
        socket->shutdown();
        socket->shutdown();
        auto another = factory.stage(cfg);
        check(std::holds_alternative<std::unique_ptr<m::SocketIo>>(another));
        auto second = std::move(std::get<0>(another));
        pool->shutdown();
        check(second->submit(ws::Open{},
                             ws::ReceiverPin::callback(
                                 [target = std::make_shared<Receipt>()](auto reply) noexcept {
                                     target->resume(std::move(reply));
                                 })) == ws::Admission::closed);
    } else
        pool->shutdown();
    check(std::holds_alternative<ws::Cancelled>(join(&loop, pending)));
    check(socket->submit(ws::Probe{},
                         ws::ReceiverPin::callback(
                             [target = std::make_shared<Receipt>()](auto reply) noexcept {
                                 target->resume(std::move(reply));
                             })) == ws::Admission::closed);
    refused = factory.stage(cfg);
    check(std::get<ws::InitFailure>(refused).code == ws::InitCode::closed);
    socket.reset();
    pool = {};
    uv_run(&loop, UV_RUN_DEFAULT);
    check(uv_loop_close(&loop) == 0);
    std::cout << "passed\n";
}
