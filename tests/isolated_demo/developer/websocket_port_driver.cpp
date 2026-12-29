#include <pal_native/transfer.hpp>
#include <utility>
#include <pal_native/interop/uv/handle.hpp>
#include "fixture_worker.hpp"
#include "cancellation_probe.hpp"
#include "pal_native/websocket_awaitable.hpp"
#include "pal_native/static_flow.hpp"
#include <flow/flow.h>
#include <executor/uv_executor.h>
#include <uv.h>
#include <iostream>
#include <source_location>
#include <cstdlib>
namespace transfer = pal::native_v1::transfer;

using namespace pal::native_v1::ws;
void check(bool b, std::source_location l) {
    if (!b) {
        std::cerr << "check failed at " << l.line() << "\n";
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

ReceiverPin refused_receiver() {
    return ReceiverPin::callback([](Result) noexcept { std::abort(); });
}
// A Port retains the revocable slot independently of the connection.
// Keep this ticket through the replacement and both close callbacks.
struct Client {
    std::unique_ptr<Connection> owner;
    Connection::Port submission;
    explicit Client(std::unique_ptr<Connection> connection)
        : owner(transfer::move(connection)), submission(owner->port()) {}
    void retire() {
        owner.reset();
    }
};
struct Test {
    flux_foundry::uv_executor ff;
    std::unique_ptr<Connection> socket;
    using Commands = pal::native_v1::LoopCommands<Test>;
    Commands commands{lease::access::make_rw(*this)};
    uv_loop_t* loop;
    std::string mode;
    uv_timer_t timer{};
    bool timer_open = false;
    unsigned step = 0;
    Test(std::unique_ptr<Connection> value, uv_loop_t* l, std::string m)
        : ff(l, 32), socket(transfer::move(value)), loop(l), mode(transfer::move(m)) {}
    void stop() noexcept {
        if (timer_open) {
            uv_timer_stop(&timer);
            uv_close(pal::native_v1::interop::uv_handle(&timer), nullptr);
            timer_open = false;
        }
        socket->shutdown();
        socket->shutdown(); // repeated Stop must have no further effects
        CHECK((socket->submit(Open{}, refused_receiver()) == Admission::closed));
        CHECK((socket->submit(Probe{}, refused_receiver()) == Admission::closed));
        ff.close();
    }
    void issue(Action action) noexcept {
        using namespace flux_foundry;
        struct CommandCompletion {
            using value_type = result_t<Result, WaitFailure>;
            Commands::Route owner;
            void emplace(value_type result) noexcept {
                CHECK(result.has_value());
                owner->call<&Test::receive>(transfer::move(result).value());
            }
        };
        static const auto blueprint = make_blueprint<Command, WaitFailure>() |
                                      pal::native_v1::ff_static::await_inline<Awaitable>() | end();
        make_runner_view(blueprint, CommandCompletion{commands.port()})(
            Command{socket->port(), transfer::move(action)});
    }
    void receive(Result value) noexcept {
        using FailureKind = pal::native_v1::http::FailureKind;
        if (mode == "fresh_probe") {
            if (step++ == 0) {
                CHECK(std::get<Available>(value).open == false);
                issue(Send{{MessageKind::text, "not submitted"}, 1000});
            } else {
                auto* f = std::get_if<Failure>(&value);
                CHECK(f && f->kind == FailureKind::closed && f->extent == Extent::not_connected);
                stop();
            }
            return;
        }
        if (mode == "duplicate_open") {
            switch (step++) {
            case 0:
                CHECK(std::holds_alternative<Opened>(value));
                issue(Open{});
                break;
            case 1: {
                auto* f = std::get_if<Failure>(&value);
                CHECK(f && f->kind == FailureKind::invalid_request);
                issue(Probe{});
                break;
            }
            case 2:
                CHECK(std::get<Available>(value).open);
                issue(Send{{MessageKind::text, "hello"}, 2000});
                break;
            case 3:
                CHECK(std::holds_alternative<Sent>(value));
                issue(Receive{2000});
                break;
            case 4: {
                auto* m = std::get_if<Message>(&value);
                CHECK(m && m->bytes == "still open");
                stop();
                break;
            }
            default:
                CHECK(false);
            }
            return;
        }
        if (mode == "rejected_terminal" || mode == "peer_terminal") {
            switch (step++) {
            case 0:
                if (mode == "rejected_terminal") {
                    auto* rejected = std::get_if<Rejected>(&value);
                    CHECK(rejected && rejected->status == 401);
                    ++step;
                    issue(Probe{});
                } else {
                    CHECK(std::holds_alternative<Opened>(value));
                    issue(Receive{2000});
                }
                break;
            case 1: {
                auto* closed = std::get_if<Closed>(&value);
                CHECK(closed && closed->code == 1000 && closed->reason == "done");
                issue(Probe{});
                break;
            }
            case 2:
                CHECK(!std::get<Available>(value).open);
                issue(Open{});
                break;
            case 3: {
                auto* f = std::get_if<Failure>(&value);
                CHECK(f && f->kind == FailureKind::invalid_request &&
                      f->extent == Extent::not_connected);
                issue(Receive{2000});
                break;
            }
            case 4: {
                auto* f = std::get_if<Failure>(&value);
                CHECK(f && f->kind == FailureKind::closed && f->extent == Extent::not_connected);
                stop();
                break;
            }
            default:
                CHECK(false);
            }
            return;
        }
        if (mode == "handshake_cancel") {
            CHECK(std::holds_alternative<Cancelled>(value));
            stop();
            return;
        }
        if (mode == "chunk_cancel") {
            if (step++ == 0) {
                CHECK(std::holds_alternative<Opened>(value));
                pal::native_v1::http::ChunkBody body;
                auto chunk =
                    pal::native_v1::http::Pool::seal_upload_chunk(std::string(256 * 1024, 'x'));
                body.chunks.assign(128, chunk); // 32 MiB, pins only; force backpressure.
                CHECK((uv_timer_init(loop, &timer) == 0));
                timer_open = true;
                uv_handle_set_data(pal::native_v1::interop::uv_handle(&timer), this);
                CHECK((uv_timer_start(
                           &timer,
                           [](uv_timer_t* h) noexcept {
                               static_cast<Test*>(h->data)->socket->shutdown();
                           },
                           50, 0) == 0));
                issue(Send{{MessageKind::binary, {}}, 3000, transfer::move(body)});
            } else {
                CHECK(std::holds_alternative<Cancelled>(value));
                stop();
            }
            return;
        }
        if (mode == "chunk_text" || mode == "chunk_binary" || mode == "chunk_invalid") {
            using pal::native_v1::http::ChunkBody;
            using pal::native_v1::http::Pool;
            if (step == 0) {
                CHECK(std::holds_alternative<Opened>(value));
                ++step;
                ChunkBody body;
                auto add = [out = &body](std::string bytes) {
                    out->chunks.push_back(Pool::seal_upload_chunk(transfer::move(bytes)));
                };
                if (mode == "chunk_text") {
                    body.chunks.push_back(Pool::seal_upload_text_chunk("hello"));
                    add("\xe4");
                    add("\xb8\x96\xe7");
                    add("\x95\x8c");
                    for (unsigned i = 0; i < 10; ++i)
                        body.chunks.push_back(
                            Pool::seal_upload_text_chunk(std::string(128 * 1024, 'x')));
                    issue(Send{{MessageKind::text, {}}, 3000, transfer::move(body)});
                } else if (mode == "chunk_binary") {
                    add(std::string("\0\xff\x80", 3));
                    add(std::string(1024 * 1024, 'x'));
                    add(std::string(1024 * 1024, 'y'));
                    issue(Send{{MessageKind::binary, {}}, 3000, transfer::move(body)});
                } else {
                    add("\xe4");
                    add("bad");
                    issue(Send{{MessageKind::text, {}}, 3000, transfer::move(body)});
                }
                return;
            }
            if (mode == "chunk_invalid" && step >= 1 && step <= 5) {
                auto* refused = std::get_if<Failure>(&value);
                CHECK(refused && refused->kind == FailureKind::invalid_request &&
                      refused->extent == Extent::connected);
                auto index = step++;
                if (index == 1)
                    issue(Send{{MessageKind::binary, {}}, 2000, ChunkBody{{{}}}});
                else if (index == 2)
                    issue(Send{
                        {MessageKind::binary, {}}, 2000, ChunkBody{{Pool::seal_upload_chunk("")}}});
                else if (index == 3)
                    issue(Send{{MessageKind::binary, "conflict"},
                               2000,
                               ChunkBody{{Pool::seal_upload_chunk("one")}}});
                else if (index == 4)
                    issue(Send{{MessageKind::binary, {}},
                               2000,
                               ChunkBody{{Pool::seal_upload_chunk(std::string(20, 'x'))}}});
                else
                    issue(Send{{MessageKind::text, "hello"}, 2000});
                return;
            }
            if (step == 1 || (mode == "chunk_invalid" && step == 6)) {
                CHECK(std::holds_alternative<Sent>(value));
                step = 7;
                issue(Receive{3000});
                return;
            }
            auto* answer = std::get_if<Message>(&value);
            CHECK(answer && answer->kind == MessageKind::text && answer->bytes == "ok");
            stop();
            return;
        }
        if (auto* f = std::get_if<Failure>(&value)) {
            std::cerr << "failure " << static_cast<int>(f->kind) << " code " << f->transport_code
                      << " extent " << static_cast<int>(f->extent) << "\n";
            CHECK((mode == "limit" && f->kind == pal::native_v1::http::FailureKind::limit) ||
                  (mode == "timeout" && f->kind == pal::native_v1::http::FailureKind::timeout) ||
                  mode == "untrusted");
            stop();
            return;
        }
        if (mode == "rejected") {
            auto* r = std::get_if<Rejected>(&value);
            CHECK(r && r->status == 401);
            CHECK(!r->headers.empty());
            stop();
            return;
        }
        if (mode == "cancel" && std::holds_alternative<Cancelled>(value)) {
            stop();
            return;
        }
        if (step == 0) {
            CHECK(std::holds_alternative<Opened>(value));
            ++step;
            if (mode == "large")
                issue(Send{{MessageKind::binary, std::string(2 * 1024 * 1024, 'x')}, 3000});
            else
                issue(Send{{MessageKind::text, "hello"}, 2000});
            return;
        }
        if (step == 1) {
            CHECK(std::holds_alternative<Sent>(value));
            ++step;
            issue(Receive{mode == "timeout" ? 100u : 3000u});
            return;
        }
        if (step == 2) {
            auto* m = std::get_if<Message>(&value);
            if (mode == "large") {
                CHECK(m && m->kind == MessageKind::binary && m->bytes.size() == 2 * 1024 * 1024);
                CHECK((m->bytes == std::string(2 * 1024 * 1024, 'y')));
                stop();
                return;
            }
            CHECK(m && m->kind == MessageKind::text && m->bytes == "hello\xe4\xb8\x96\xe7\x95\x8c");
            ++step;
            issue(Send{{MessageKind::binary, std::string("\0\xff\x80", 3)}, 2000});
            return;
        }
        if (step == 3) {
            CHECK(std::holds_alternative<Sent>(value));
            ++step;
            issue(Receive{2000});
            return;
        }
        if (step == 4) {
            auto* m = std::get_if<Message>(&value);
            CHECK(
                (m && m->kind == MessageKind::binary && m->bytes == std::string("\0\xff\x80", 3)));
            ++step;
            issue(Receive{2000});
            return;
        }
        auto* c = std::get_if<Closed>(&value);
        CHECK(c && c->code == 1000 && c->reason == "done");
        stop();
    }
};
int main(int argc, char** argv) {
    CHECK(argc >= 3);
    uv_loop_t loop{};
    CHECK(uv_loop_init(&loop) == 0);
    {
        Connect config;
        config.url.assign(argv[1]);
        config.proxy = pal::native_v1::http::ProxyPolicy::direct;
        config.headers.push_back({"X-Arbitrary", "one"});
        config.timeout_ms = 3000;
        if (argc >= 4)
            config.ca_bundle.emplace(argv[3]);
        if (std::string_view(argv[2]) == "limit" || std::string_view(argv[2]) == "chunk_invalid")
            config.max_message_bytes = 10;
        auto created = Connection::create(&loop, transfer::move(config));
        CHECK(std::holds_alternative<std::unique_ptr<Connection>>(created));
        auto owner = std::get<std::unique_ptr<Connection>>(transfer::move(created));
        if (std::string_view(argv[2]) == "owner_pin") {
            flux_foundry::uv_executor ff(&loop, 32);
            fixture::CancellationProbe probe;
            Client client(transfer::move(owner));
            auto submission = client.submission;
            CHECK((submission.submit(Probe{}, ReceiverPin{}) == Admission::invalid));
            fixture::Worker other([submission]() noexcept {
                CHECK((submission.submit(Probe{}, ReceiverPin{}) == Admission::closed));
            });
            other.join();
            CHECK((submission.submit(Open{}, probe.receiver<ReceiverPin, Cancelled>()) ==
                   Admission::queued));
            CHECK(probe.waiting());
            client.retire(); // no live wrapper; the final uv close owns retirement
            CHECK((submission.submit(Probe{}, ReceiverPin{}) == Admission::closed));
            Connect replacement;
            replacement.url.assign(argv[1]);
            auto next = Connection::create(&loop, transfer::move(replacement));
            CHECK(std::holds_alternative<std::unique_ptr<Connection>>(next));
            auto replacement_owner = std::get<std::unique_ptr<Connection>>(transfer::move(next));
            CHECK((replacement_owner->port().submit(Probe{}, ReceiverPin{}) == Admission::invalid));
            CHECK((submission.submit(Probe{}, ReceiverPin{}) == Admission::closed));
            replacement_owner.reset();
            ff.close();
            uv_run(&loop, UV_RUN_DEFAULT);
            CHECK(probe.cancelled());
            CHECK((submission.submit(Open{}, ReceiverPin{}) == Admission::closed));
        } else {
            Test test{transfer::move(owner), &loop, argv[2]};
            if (test.mode == "pre_cancel") {
                fixture::CancellationProbe probe;
                CHECK((test.socket->submit(Open{}, probe.receiver<ReceiverPin, Cancelled>()) ==
                       Admission::queued));
                CHECK((test.socket->submit(Probe{}, refused_receiver()) == Admission::busy));
                test.socket->shutdown();
                test.socket->shutdown();
                CHECK((test.socket->submit(Open{}, refused_receiver()) == Admission::closed));
                test.ff.close();
                uv_run(&loop, UV_RUN_DEFAULT);
                CHECK(probe.cancelled());
            } else {
                if (test.mode == "cancel" || test.mode == "handshake_cancel") {
                    CHECK((uv_timer_init(&loop, &test.timer) == 0));
                    test.timer_open = true;
                    uv_handle_set_data(pal::native_v1::interop::uv_handle(&test.timer), &test);
                    uv_timer_start(
                        &test.timer,
                        [](uv_timer_t* h) noexcept {
                            static_cast<Test*>(h->data)->socket->shutdown();
                        },
                        test.mode == "handshake_cancel" ? 500 : 100, 0);
                }
                if (test.mode == "fresh_probe")
                    test.issue(Probe{});
                else
                    test.issue(Open{});
                uv_run(&loop, UV_RUN_DEFAULT);
            }
        }
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    CHECK(uv_loop_close(&loop) == 0);
    std::cout << "passed\n";
}
