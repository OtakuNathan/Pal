#include "pal_native/websocket_awaitable.hpp"
#include "pal_native/static_flow.hpp"
#include <flow/flow.h>
#include <executor/uv_executor.h>
#include <uv.h>
#include <iostream>
#include <source_location>
#include <cstdlib>

using namespace pal::native_v1::ws;
void check(bool b, std::source_location l = std::source_location::current()) {
    if (!b) {
        std::cerr << "check failed at " << l.line() << "\n";
        std::abort();
    }
}
struct NeverReceiver final : Receiver {
    void resume(Result) noexcept override {
        check(false);
    }
};
struct PreCancelReceiver final : Receiver {
    unsigned calls = 0;
    void resume(Result value) noexcept override {
        check(std::holds_alternative<Cancelled>(value));
        check(++calls == 1);
    }
};
struct LifetimeReceiver final : Receiver {
    unsigned& receipts;
    unsigned& destroyed;
    LifetimeReceiver(unsigned& r, unsigned& d) : receipts(r), destroyed(d) {}
    ~LifetimeReceiver() override {
        ++destroyed;
    }
    void resume(Result value) noexcept override {
        check(std::holds_alternative<Cancelled>(value));
        ++receipts;
    }
};
struct Test {
    Connection& socket;
    flux_foundry::uv_executor& ff;
    uv_loop_t* loop;
    std::string mode;
    uv_timer_t timer{};
    bool timer_open = false;
    unsigned step = 0;
    void stop() noexcept {
        if (timer_open) {
            uv_timer_stop(&timer);
            uv_close(reinterpret_cast<uv_handle_t*>(&timer), nullptr);
            timer_open = false;
        }
        socket.shutdown();
        socket.shutdown(); // repeated Stop must have no further effects
        auto never = std::make_shared<NeverReceiver>();
        check(socket.submit(Open{}, ReceiverPin::callback([target = never](auto reply) noexcept {
                                target->resume(std::move(reply));
                            })) == Admission::closed);
        check(socket.submit(Probe{}, ReceiverPin::callback([target = never](auto reply) noexcept {
                                target->resume(std::move(reply));
                            })) == Admission::closed);
        ff.close();
    }
    void issue(Action action) noexcept {
        using namespace flux_foundry;
        struct CommandCompletion {
            using value_type = result_t<Result, WaitFailure>;
            Test* owner;
            void emplace(value_type&& result) noexcept {
                check(result.has_value());
                owner->receive(std::move(result).value());
            }
        };
        static const auto blueprint = make_blueprint<Command, WaitFailure>() |
                                      pal::native_v1::ff_static::await_inline<Awaitable>() | end();
        make_runner_view(blueprint,
                         CommandCompletion{this})(Command{socket.port(), std::move(action)});
    }
    void receive(Result value) noexcept {
        using FailureKind = pal::native_v1::http::FailureKind;
        if (mode == "fresh_probe") {
            if (step++ == 0) {
                check(std::get<Available>(value).open == false);
                issue(Send{{MessageKind::text, "not submitted"}, 1000});
            } else {
                auto* f = std::get_if<Failure>(&value);
                check(f && f->kind == FailureKind::closed && f->extent == Extent::not_connected);
                stop();
            }
            return;
        }
        if (mode == "duplicate_open") {
            switch (step++) {
            case 0:
                check(std::holds_alternative<Opened>(value));
                issue(Open{});
                break;
            case 1: {
                auto* f = std::get_if<Failure>(&value);
                check(f && f->kind == FailureKind::invalid_request);
                issue(Probe{});
                break;
            }
            case 2:
                check(std::get<Available>(value).open);
                issue(Send{{MessageKind::text, "hello"}, 2000});
                break;
            case 3:
                check(std::holds_alternative<Sent>(value));
                issue(Receive{2000});
                break;
            case 4: {
                auto* m = std::get_if<Message>(&value);
                check(m && m->bytes == "still open");
                stop();
                break;
            }
            default:
                check(false);
            }
            return;
        }
        if (mode == "rejected_terminal" || mode == "peer_terminal") {
            switch (step++) {
            case 0:
                if (mode == "rejected_terminal") {
                    auto* rejected = std::get_if<Rejected>(&value);
                    check(rejected && rejected->status == 401);
                    ++step;
                    issue(Probe{});
                } else {
                    check(std::holds_alternative<Opened>(value));
                    issue(Receive{2000});
                }
                break;
            case 1: {
                auto* closed = std::get_if<Closed>(&value);
                check(closed && closed->code == 1000 && closed->reason == "done");
                issue(Probe{});
                break;
            }
            case 2:
                check(!std::get<Available>(value).open);
                issue(Open{});
                break;
            case 3: {
                auto* f = std::get_if<Failure>(&value);
                check(f && f->kind == FailureKind::invalid_request &&
                      f->extent == Extent::not_connected);
                issue(Receive{2000});
                break;
            }
            case 4: {
                auto* f = std::get_if<Failure>(&value);
                check(f && f->kind == FailureKind::closed && f->extent == Extent::not_connected);
                stop();
                break;
            }
            default:
                check(false);
            }
            return;
        }
        if (mode == "handshake_cancel") {
            check(std::holds_alternative<Cancelled>(value));
            stop();
            return;
        }
        if (mode == "chunk_cancel") {
            if (step++ == 0) {
                check(std::holds_alternative<Opened>(value));
                pal::native_v1::http::ChunkBody body;
                auto chunk =
                    pal::native_v1::http::Pool::seal_upload_chunk(std::string(256 * 1024, 'x'));
                body.chunks.assign(128, chunk); // 32 MiB, pins only; force backpressure.
                check(uv_timer_init(loop, &timer) == 0);
                timer_open = true;
                timer.data = this;
                check(uv_timer_start(
                          &timer,
                          [](uv_timer_t* h) noexcept {
                              static_cast<Test*>(h->data)->socket.shutdown();
                          },
                          50, 0) == 0);
                issue(Send{{MessageKind::binary, {}}, 3000, std::move(body)});
            } else {
                check(std::holds_alternative<Cancelled>(value));
                stop();
            }
            return;
        }
        if (mode == "chunk_text" || mode == "chunk_binary" || mode == "chunk_invalid") {
            using pal::native_v1::http::ChunkBody;
            using pal::native_v1::http::Pool;
            if (step == 0) {
                check(std::holds_alternative<Opened>(value));
                ++step;
                ChunkBody body;
                auto add = [&](std::string bytes) {
                    body.chunks.push_back(Pool::seal_upload_chunk(std::move(bytes)));
                };
                if (mode == "chunk_text") {
                    body.chunks.push_back(Pool::seal_upload_text_chunk("hello"));
                    add("\xe4");
                    add("\xb8\x96\xe7");
                    add("\x95\x8c");
                    for (unsigned i = 0; i < 10; ++i)
                        body.chunks.push_back(
                            Pool::seal_upload_text_chunk(std::string(128 * 1024, 'x')));
                    issue(Send{{MessageKind::text, {}}, 3000, std::move(body)});
                } else if (mode == "chunk_binary") {
                    add(std::string("\0\xff\x80", 3));
                    add(std::string(1024 * 1024, 'x'));
                    add(std::string(1024 * 1024, 'y'));
                    issue(Send{{MessageKind::binary, {}}, 3000, std::move(body)});
                } else {
                    add("\xe4");
                    add("bad");
                    issue(Send{{MessageKind::text, {}}, 3000, std::move(body)});
                }
                return;
            }
            if (mode == "chunk_invalid" && step >= 1 && step <= 5) {
                auto* refused = std::get_if<Failure>(&value);
                check(refused && refused->kind == FailureKind::invalid_request &&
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
                check(std::holds_alternative<Sent>(value));
                step = 7;
                issue(Receive{3000});
                return;
            }
            auto* answer = std::get_if<Message>(&value);
            check(answer && answer->kind == MessageKind::text && answer->bytes == "ok");
            stop();
            return;
        }
        if (auto* f = std::get_if<Failure>(&value)) {
            std::cerr << "failure " << static_cast<int>(f->kind) << " code " << f->transport_code
                      << " extent " << static_cast<int>(f->extent) << "\n";
            check((mode == "limit" && f->kind == pal::native_v1::http::FailureKind::limit) ||
                  (mode == "timeout" && f->kind == pal::native_v1::http::FailureKind::timeout) ||
                  mode == "untrusted");
            stop();
            return;
        }
        if (mode == "rejected") {
            auto* r = std::get_if<Rejected>(&value);
            check(r && r->status == 401);
            check(!r->headers.empty());
            stop();
            return;
        }
        if (mode == "cancel" && std::holds_alternative<Cancelled>(value)) {
            stop();
            return;
        }
        if (step == 0) {
            check(std::holds_alternative<Opened>(value));
            ++step;
            if (mode == "large")
                issue(Send{{MessageKind::binary, std::string(2 * 1024 * 1024, 'x')}, 3000});
            else
                issue(Send{{MessageKind::text, "hello"}, 2000});
            return;
        }
        if (step == 1) {
            check(std::holds_alternative<Sent>(value));
            ++step;
            issue(Receive{mode == "timeout" ? 100u : 3000u});
            return;
        }
        if (step == 2) {
            auto* m = std::get_if<Message>(&value);
            if (mode == "large") {
                check(m && m->kind == MessageKind::binary && m->bytes.size() == 2 * 1024 * 1024);
                check(m->bytes == std::string(2 * 1024 * 1024, 'y'));
                stop();
                return;
            }
            check(m && m->kind == MessageKind::text && m->bytes == "hello\xe4\xb8\x96\xe7\x95\x8c");
            ++step;
            issue(Send{{MessageKind::binary, std::string("\0\xff\x80", 3)}, 2000});
            return;
        }
        if (step == 3) {
            check(std::holds_alternative<Sent>(value));
            ++step;
            issue(Receive{2000});
            return;
        }
        if (step == 4) {
            auto* m = std::get_if<Message>(&value);
            check(m && m->kind == MessageKind::binary && m->bytes == std::string("\0\xff\x80", 3));
            ++step;
            issue(Receive{2000});
            return;
        }
        auto* c = std::get_if<Closed>(&value);
        check(c && c->code == 1000 && c->reason == "done");
        stop();
    }
};
int main(int argc, char** argv) {
    check(argc >= 3);
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    {
        flux_foundry::uv_executor ff(&loop, 32);
        Connect config;
        config.url = argv[1];
        config.proxy = pal::native_v1::http::ProxyPolicy::direct;
        config.headers = {{"X-Arbitrary", "one"}};
        config.timeout_ms = 3000;
        if (argc >= 4)
            config.ca_bundle = argv[3];
        if (std::string_view(argv[2]) == "limit" || std::string_view(argv[2]) == "chunk_invalid")
            config.max_message_bytes = 10;
        auto created = Connection::create(&loop, std::move(config));
        check(std::holds_alternative<std::unique_ptr<Connection>>(created));
        auto& owner = std::get<std::unique_ptr<Connection>>(created);
        if (std::string_view(argv[2]) == "owner_pin") {
            unsigned receipts = 0, destroyed = 0;
            auto receiver = std::make_shared<LifetimeReceiver>(receipts, destroyed);
            auto submission = owner->port();
            check(submission.submit(Probe{}, ReceiverPin{}) == Admission::invalid);
            std::thread other([submission] {
                check(submission.submit(Probe{}, ReceiverPin{}) == Admission::closed);
            });
            other.join();
            check(submission.submit(Open{},
                                    ReceiverPin::callback([target = receiver](auto reply) noexcept {
                                        target->resume(std::move(reply));
                                    })) == Admission::queued);
            receiver.reset();
            check(!destroyed);
            owner.reset(); // no live wrapper; the final uv close owns retirement
            check(submission.submit(Probe{}, ReceiverPin{}) == Admission::closed);
            Connect replacement;
            replacement.url = argv[1];
            auto next = Connection::create(&loop, std::move(replacement));
            check(std::holds_alternative<std::unique_ptr<Connection>>(next));
            auto replacement_owner = std::move(std::get<std::unique_ptr<Connection>>(next));
            check(replacement_owner->port().submit(Probe{}, ReceiverPin{}) == Admission::invalid);
            check(submission.submit(Probe{}, ReceiverPin{}) == Admission::closed);
            replacement_owner.reset();
            ff.close();
            uv_run(&loop, UV_RUN_DEFAULT);
            check(receipts == 1 && destroyed == 1);
            check(submission.submit(Open{}, ReceiverPin{}) == Admission::closed);
        } else {
            auto& connection = *owner;
            Test test{connection, ff, &loop, argv[2]};
            if (test.mode == "pre_cancel") {
                auto receiver = std::make_shared<PreCancelReceiver>();
                auto never = std::make_shared<NeverReceiver>();
                check(connection.submit(
                          Open{}, ReceiverPin::callback([target = receiver](auto reply) noexcept {
                              target->resume(std::move(reply));
                          })) == Admission::queued);
                check(connection.submit(
                          Probe{}, ReceiverPin::callback([target = never](auto reply) noexcept {
                              target->resume(std::move(reply));
                          })) == Admission::busy);
                connection.shutdown();
                connection.shutdown();
                check(connection.submit(
                          Open{}, ReceiverPin::callback([target = never](auto reply) noexcept {
                              target->resume(std::move(reply));
                          })) == Admission::closed);
                ff.close();
                uv_run(&loop, UV_RUN_DEFAULT);
                check(receiver->calls == 1);
            } else {
                if (test.mode == "cancel" || test.mode == "handshake_cancel") {
                    check(uv_timer_init(&loop, &test.timer) == 0);
                    test.timer_open = true;
                    test.timer.data = &test;
                    uv_timer_start(
                        &test.timer,
                        [](uv_timer_t* h) noexcept {
                            static_cast<Test*>(h->data)->socket.shutdown();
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
    check(uv_loop_close(&loop) == 0);
    std::cout << "passed\n";
}
