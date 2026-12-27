#include "pal_native/http_awaitable.hpp"
#include "pal_native/static_flow.hpp"
#include <flow/flow.h>
#include <executor/uv_executor.h>
#include <uv.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <source_location>
#include <string_view>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "HTTP driver must compile without exceptions"
#endif

using namespace pal::native_v1::http;
void check(bool condition, std::source_location loc = std::source_location::current()) {
    if (!condition) {
        std::cerr << "check failed: " << loc.line() << "\n";
        std::abort();
    }
}

struct RefusedPull final : Receiver {
    void resume(Observation) noexcept override {
        std::abort();
    }
};
struct Consumer final : Receiver {
    Pool& pool;
    flux_foundry::uv_executor& ff;
    uv_loop_t& loop;
    RequestId id{0};
    std::string mode;
    unsigned status = 0, events = 0, activities = 0, completed = 0;
    std::string url;
    std::string bytes;
    ChunkBody reusable;
    ChunkBody upload_body() {
        if (reusable.chunks.empty()) {
            constexpr std::size_t length = 1024 * 1024 + 17;
            std::string block("prefix");
            block.resize(6 + length);
            for (std::size_t i = 0; i < length; ++i)
                block[6 + i] = static_cast<char>(i % 251);
            block += "tail";
            auto allocation = Pool::seal_upload_chunk(std::move(block));
            // These fixed coordinates are backed by a single sealed allocation;
            // both requests keep their own checked subrange pins.
            auto prefix = allocation.slice(0, 6), sealed = allocation.slice(6, length),
                 tail = allocation.slice(6 + length, 4);
            auto empty = allocation.slice(6, 0);
            if (!prefix || !sealed || !tail || !empty)
                std::abort();
            std::array<UploadInsertion, 2> insertions{
                {{1, 0, *sealed, *prefix}, {3, length, *sealed, *tail}}};
            auto patched =
                insert_upload_chunks(ChunkBody{{*empty, *sealed, *empty, *sealed}}, insertions);
            if (!std::holds_alternative<ChunkBody>(patched))
                std::abort();
            reusable = std::move(std::get<ChunkBody>(patched));
        }
        return reusable;
    }
    Request request() {
        Request r{"POST",
                  url,
                  {{"X-Arbitrary", "one"}, {"X-Arbitrary", "two"}},
                  std::string("\0\xff\x80", 3),
                  Framing::auto_sse};
        if (mode.starts_with("upload")) {
            r.body.reset();
            if (mode == "upload_empty")
                r.chunk_body = ChunkBody{{Pool::seal_upload_chunk({})}};
            else {
                r.chunk_body = upload_body();
                if (mode == "upload_cancel") {
                    // Repeated pins, not 32 flat megabytes. The peer does
                    // not read, forcing cancel while upload can be pending.
                    auto chunk = reusable.chunks[2];
                    r.chunk_body->chunks.assign(32, chunk);
                    r.headers.push_back({"Expect", ""});
                }
            }
        }
        return r;
    }
    bool ended = false;
    uv_timer_t cancel_timer{};
    bool timer_open = false;
    Consumer(Pool& p, flux_foundry::uv_executor& e, uv_loop_t& l, std::string m)
        : pool(p), ff(e), loop(l), mode(std::move(m)) {}
    void stop() noexcept {
        ended = true;
        if (timer_open) {
            uv_timer_stop(&cancel_timer);
            uv_close(reinterpret_cast<uv_handle_t*>(&cancel_timer), nullptr);
            timer_open = false;
        }
        pool.retire();
        ff.close();
    }
    void pull() noexcept {
        using namespace flux_foundry;
        struct PullCompletion {
            using value_type = result_t<Observation, NextFailure>;
            Consumer* owner;
            void emplace(value_type&& result) noexcept {
                check(result.has_value());
                owner->resume(std::move(result).value());
            }
        };
        static const auto blueprint = make_blueprint<Pull, NextFailure>() |
                                      pal::native_v1::ff_static::await_inline<NextAwaitable>() |
                                      end();
        make_runner_view(blueprint, PullCompletion{this})(Pull{&pool, id});
    }
    void resume(Observation o) noexcept override {
        if (auto* h = std::get_if<Head>(&o)) {
            status = h->status;
            if (mode == "idle_pause") {
                check(uv_timer_init(&loop, &cancel_timer) == 0);
                timer_open = true;
                cancel_timer.data = this;
                check(uv_timer_start(
                          &cancel_timer,
                          [](uv_timer_t* timer) noexcept {
                              static_cast<Consumer*>(timer->data)->pull();
                          },
                          900, 0) == 0);
                return;
            }
            if (mode == "echo" || mode == "error") {
                unsigned copies = 0;
                for (auto const& item : h->headers)
                    if (item.name == "X-Repeated")
                        ++copies;
                check(copies == 2);
            }
        } else if (auto* c = std::get_if<Chunk>(&o))
            bytes += c->bytes;
        else if (auto* s = std::get_if<SseEvent>(&o)) {
            if (mode == "idle_progress" || mode == "total_progress")
                check(s->data == "[DONE]");
            else if (events == 0)
                check(s->event == "custom" && s->id == "abc" && s->retry_ms == 17 &&
                      s->data == "[DONE]");
            else if (events == 1)
                check(s->data == "not JSON\nsecond line");
            else
                check(false);
            ++events;
        } else if (std::holds_alternative<Activity>(o))
            ++activities;
        else if (std::holds_alternative<End>(o)) {
            check(mode != "cancel" && mode != "upload_cancel" && mode != "untrusted" &&
                  mode != "limit" && mode != "timeout" && mode != "idle_stall" &&
                  mode != "idle_before_head" && mode != "total_progress");
            check(status == (mode == "error" ? 418u : 200u));
            if (mode == "echo" || mode == "error" || mode == "tls" || mode == "reuse")
                check(bytes == std::string("\0\xff\x80", 3));
            if (mode == "large" || mode == "idle_pause") {
                check(bytes.size() == 100000);
                for (std::size_t i = 0; i < bytes.size(); ++i)
                    check(bytes[i] == static_cast<char>('0' + i % 10));
            }
            if (mode == "sse")
                check(events == 2);
            if (mode == "idle_progress")
                check(events == 1 && activities > 0);
            if (mode == "upload_empty")
                check(bytes.empty());
            if (mode == "upload" || mode == "upload_reuse") {
                std::size_t offset = 0;
                for (auto const& chunk : reusable.chunks) {
                    check(std::string_view(bytes).substr(offset, chunk.bytes().size()) ==
                          chunk.bytes());
                    offset += chunk.bytes().size();
                }
                check(bytes.size() == offset);
            }
            if ((mode == "reuse" || mode == "upload_reuse") && ++completed == 1) {
                bytes.clear();
                status = 0;
                auto a = pool.submit(request());
                check(std::holds_alternative<RequestId>(a));
                id = std::get<RequestId>(a);
                pull();
                return;
            }
            stop();
            return;
        } else if (std::holds_alternative<Cancelled>(o)) {
            check(mode == "cancel" || mode == "upload_cancel");
            stop();
            return;
        } else if (auto* f = std::get_if<Failure>(&o)) {
            std::cerr << "failure " << static_cast<int>(f->kind) << " code " << f->transport_code
                      << " status " << status << "\n";
            check((mode == "limit" && f->kind == FailureKind::limit) ||
                  (mode == "untrusted" && status == 0) ||
                  ((mode == "timeout" || mode == "idle_stall" || mode == "idle_before_head" ||
                    mode == "total_progress") &&
                   f->kind == FailureKind::timeout));
            if (mode == "idle_stall" || mode == "total_progress")
                check(status == 200 && f->extent == SubmissionExtent::headers_received);
            if (mode == "idle_before_head")
                check(status == 0 && f->extent == SubmissionExtent::unknown);
            stop();
            return;
        }
        pull();
    }
};
int main(int argc, char** argv) {
    check(argc >= 3);
    std::optional<std::string> socket;
    if (auto const* named = std::getenv("PAL_HTTP_DRIVER_SOCKET"); named && *named)
        socket = std::string(named);
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    if (std::string_view(argv[2]) == "socket_refused") {
        // A path that cannot be dialed refuses the pool itself: no pool exists to fall back with.
        auto refused = Pool::create(&loop, 2, std::nullopt, ProxyPolicy::direct, socket);
        check(!refused && refused.status.code == PoolInitCode::socket && !refused.pool);
        check(uv_loop_close(&loop) == 0);
        std::cout << "passed\n";
        return 0;
    }
    {
        flux_foundry::uv_executor ff(&loop, 32);
        auto created =
            Pool::create(&loop, 2, argc >= 4 ? std::optional<std::string>(argv[3]) : std::nullopt,
                         ProxyPolicy::direct, socket);
        check(bool(created));
        auto pool = std::move(created.pool);
        auto consumer = std::make_shared<Consumer>(*pool, ff, loop, argv[2]);
        auto& c = *consumer;
        c.url = argv[1];
        ff.dispatch(flux_foundry::uv_executor::task_t([&]() noexcept {
            Request r = c.request();
            if (c.mode == "upload") {
                auto expect_invalid = [&](Request candidate) {
                    auto refused = pool->submit(std::move(candidate));
                    auto* f = std::get_if<Failure>(&refused);
                    check(f && f->kind == FailureKind::invalid_request &&
                          f->extent == SubmissionExtent::not_connected);
                };
                auto both = r;
                both.body = "flat";
                expect_invalid(std::move(both));
                auto unsealed = r;
                unsealed.chunk_body->chunks.push_back({});
                expect_invalid(std::move(unsealed));
                auto framing = r;
                framing.headers.push_back({"Content-Length", "1"});
                expect_invalid(std::move(framing));
                auto head = r;
                head.method = "HEAD";
                expect_invalid(std::move(head));
            }
            r.timeout_ms = c.mode == "timeout" ? 100 : 3000;
            if (c.mode.starts_with("idle_")) {
                r.timeout_mode = TimeoutMode::network_inactivity;
                r.timeout_ms = 500;
            }
            if (c.mode == "total_progress")
                r.timeout_ms = 500;
            if (c.mode == "limit")
                r.max_response_bytes = 1;
            auto a = pool->submit(std::move(r));
            check(std::holds_alternative<RequestId>(a));
            c.id = std::get<RequestId>(a);
            auto retained = std::make_unique<RefusedPull>();
            auto* original = retained.get();
            check(pool->try_next(RequestId{0}, &retained) == NextAdmission::unknown &&
                  retained.get() == original);
            c.pull();
            check(pool->try_next(c.id, &retained) == NextAdmission::busy &&
                  retained.get() == original);
            check(pool->next(c.id, ReceiverPin::callback([target = consumer](auto reply) noexcept {
                                 target->resume(std::move(reply));
                             })) == NextAdmission::busy);
            if (c.mode != "reuse" && c.mode != "upload_reuse") {
                pool->retire();
                Request refused{"GET", argv[1], {}, {}};
                check(std::holds_alternative<Failure>(pool->submit(std::move(refused))));
            }
            if (c.mode == "cancel" || c.mode == "upload_cancel") {
                check(uv_timer_init(&loop, &c.cancel_timer) == 0);
                c.timer_open = true;
                c.cancel_timer.data = &c;
                check(uv_timer_start(
                          &c.cancel_timer,
                          [](uv_timer_t* timer) noexcept {
                              auto& c = *static_cast<Consumer*>(timer->data);
                              check(c.pool.cancel(c.id));
                          },
                          100, 0) == 0);
            }
        }));
        uv_run(&loop, UV_RUN_DEFAULT);
        check(c.ended && pool->closed() && ff.closed());
        auto retained = std::make_unique<RefusedPull>();
        auto* original = retained.get();
        check(pool->try_next(c.id, &retained) == NextAdmission::closed &&
              retained.get() == original);
    }
    check(uv_loop_close(&loop) == 0);
    std::cout << "passed\n";
}
