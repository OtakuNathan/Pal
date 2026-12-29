#include <pal_native/transfer.hpp>
#include <utility>
#include <pal_native/bind_once.hpp>
#include "fixture_worker.hpp"
#include "loop_receipt.hpp"
#include "socket_owner.hpp"
#include "socket_awaitable.hpp"
#include "pal_native/static_flow.hpp"
#include <flow/flow.h>
#include <cstdlib>
#include <iostream>
#include <source_location>
namespace transfer = pal::native_v1::transfer;

namespace m = pal::native_v1::model;
namespace ws = pal::native_v1::ws;
namespace http = pal::native_v1::http;
void check(bool value, std::source_location loc) {
    if (!value) {
        std::cerr << "model socket owner failed at " << loc.line() << "\n";
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

using Receipt = fixture::LoopReceipt<ws::Result>;
auto refused_receiver() {
    return ws::ReceiverPin::callback([](ws::Result) noexcept { std::abort(); });
}
ws::Result run(uv_loop_t* loop, lease::access::exclusive_access<m::SocketIo> socket,
               ws::Action action) {
    using namespace flux_foundry;
    struct Completion {
        using value_type = result_t<ws::Result, ws::WaitFailure>;
        decltype(std::declval<Receipt>().callback()) accept;
        void emplace(value_type value) noexcept {
            CHECK(value.has_value());
            accept(transfer::move(value).value());
        }
    };
    static const auto blueprint = make_blueprint<m::SocketCommand, ws::WaitFailure>() |
                                  pal::native_v1::ff_static::await_inline<m::SocketAwaitable>() |
                                  end();
    Receipt receipt;
    make_runner_view(blueprint, Completion{receipt.callback()})(
        m::SocketCommand{transfer::move(socket), transfer::move(action)});
    return receipt.join(loop);
}
int main(int argc, char** argv) {
    CHECK(argc == 2 || argc == 3);
    bool no_network = argc == 2;
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    {
        auto pool = flux_foundry::make_lite_ptr<m::HostSocketPool>(&loop, 1);
        m::HostWebSocket factory(pool, http::ProxyPolicy::direct, {});
        ws::Connect cfg;
        cfg.url.assign(no_network ? "ws://127.0.0.1:9/unused" : argv[2]);
        cfg.headers.push_back({"X-Arbitrary", "one"});
        auto opened = factory.stage(cfg);
        CHECK(std::holds_alternative<m::SocketOwner>(opened));
        auto socket = std::get<0>(transfer::move(opened));
        auto refused = factory.stage(cfg);
        CHECK(std::get<ws::InitFailure>(refused).code == ws::InitCode::capacity);
        {
            fixture::Worker wrong(pal::native_v1::ff_static::bind_once(
                [cfg](auto other_factory, auto other_socket) noexcept {
                    CHECK(std::get<ws::InitFailure>(other_factory->stage(cfg)).code ==
                          ws::InitCode::wrong_owner);
                    CHECK((other_socket->submit(ws::Probe{}, refused_receiver()) ==
                           ws::Admission::closed));
                },
                lease::access::make_rw<lease::access::shared>(factory),
                lease::access::make_rw<lease::access::shared>(*socket.get())));
            wrong.join();
        }
        if (!no_network) {
            CHECK((std::holds_alternative<ws::Opened>(
                run(&loop, lease::access::make_rw(*socket.get()), ws::Open{}))));
            CHECK((std::holds_alternative<ws::Sent>(
                run(&loop, lease::access::make_rw(*socket.get()),
                    ws::Send{{ws::MessageKind::text, "hello"}, 1000}))));
            auto response = run(&loop, lease::access::make_rw(*socket.get()), ws::Receive{1000});
            CHECK(std::get<ws::Message>(response).bytes == "world");
        }
        Receipt pending;
        CHECK((socket->submit(no_network ? ws::Action(ws::Open{}) : ws::Action(ws::Receive{3000}),
                              ws::ReceiverPin::callback(pending.callback())) ==
               ws::Admission::queued));
        if (!no_network) {
            socket->shutdown();
            socket->shutdown();
            auto another = factory.stage(cfg);
            CHECK(std::holds_alternative<m::SocketOwner>(another));
            auto second = std::get<0>(transfer::move(another));
            pool->shutdown();
            CHECK((second->submit(ws::Open{}, refused_receiver()) == ws::Admission::closed));
        } else
            pool->shutdown();
        CHECK(std::holds_alternative<ws::Cancelled>(pending.join(&loop)));
        CHECK((socket->submit(ws::Probe{}, refused_receiver()) == ws::Admission::closed));
        auto closed = factory.stage(cfg);
        CHECK(std::get<ws::InitFailure>(closed).code == ws::InitCode::closed);
        socket.reset();
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    CHECK(uv_loop_close(&loop) == 0);
    std::cout << "passed\n";
}
