#include <pal_native/transfer.hpp>
#include <utility>
#include <pal_native/loop_commands.hpp>
#include <pal_native/interop/uv/handle.hpp>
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
namespace transfer = pal::native_v1::transfer;

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "HTTP driver must compile without exceptions"
#endif

using namespace pal::native_v1::http;
void check(bool condition, std::source_location loc) {
    if (!condition) {
        std::cerr << "check failed: " << loc.line() << "\n";
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

struct RefusedPull final : Receiver {
    void resume(Observation) noexcept {
        std::abort();
    }
};
struct Consumer final : Receiver {
    std::unique_ptr<Pool> pool;
    flux_foundry::uv_executor ff;
    uv_loop_t* loop;
    using Commands = pal::native_v1::LoopCommands<Consumer>;
    Commands commands{lease::access::make_rw(*this)};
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
            auto allocation = Pool::seal_upload_chunk(transfer::move(block));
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
            auto body = std::get<ChunkBody>(transfer::move(patched));
            lease::access::make_rw(reusable).assign(transfer::move(body));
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
                r.chunk_body.emplace(ChunkBody{{Pool::seal_upload_chunk({})}});
            else {
                r.chunk_body.emplace(upload_body());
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
    Consumer(std::unique_ptr<Pool> p, uv_loop_t* l, std::string m, std::string address)
        : pool(transfer::move(p)), ff(l, 32), loop(l), mode(transfer::move(m)),
          url(transfer::move(address)) {}
    void stop() noexcept {
        ended = true;
        if (timer_open) {
            uv_timer_stop(&cancel_timer);
            uv_close(pal::native_v1::interop::uv_handle(&cancel_timer), nullptr);
            timer_open = false;
        }
        pool->retire();
        ff.close();
    }
    void pull() noexcept {
        using namespace flux_foundry;
        struct PullCompletion {
            using value_type = result_t<Observation, NextFailure>;
            Commands::Route owner;
            void emplace(value_type result) noexcept {
                CHECK(result.has_value());
                owner->call<&Consumer::resume>(transfer::move(result).value());
            }
        };
        static const auto blueprint = make_blueprint<Pull, NextFailure>() |
                                      pal::native_v1::ff_static::await_inline<NextAwaitable>() |
                                      end();
        make_runner_view(blueprint, PullCompletion{commands.port()})(Pull{pool.get(), id});
    }
    void resume(Observation o) noexcept {
        if (auto* h = std::get_if<Head>(&o)) {
            status = h->status;
            if (mode == "idle_pause") {
                CHECK((uv_timer_init(loop, &cancel_timer) == 0));
                timer_open = true;
                uv_handle_set_data(pal::native_v1::interop::uv_handle(&cancel_timer), this);
                CHECK((uv_timer_start(
                           &cancel_timer,
                           [](uv_timer_t* timer) noexcept {
                               static_cast<Consumer*>(timer->data)->pull();
                           },
                           900, 0) == 0));
                return;
            }
            if (mode == "echo" || mode == "error") {
                unsigned copies = 0;
                for (auto item = h->headers.cbegin(); item != h->headers.cend(); ++item)
                    if (item->name == "X-Repeated")
                        ++copies;
                CHECK(copies == 2);
            }
        } else if (auto* c = std::get_if<Chunk>(&o))
            bytes += c->bytes;
        else if (auto* s = std::get_if<SseEvent>(&o)) {
            if (mode == "idle_progress" || mode == "total_progress")
                CHECK(s->data == "[DONE]");
            else if (events == 0)
                CHECK(s->event == "custom" && s->id == "abc" && s->retry_ms == 17 &&
                      s->data == "[DONE]");
            else if (events == 1)
                CHECK(s->data == "not JSON\nsecond line");
            else
                CHECK(false);
            ++events;
        } else if (std::holds_alternative<Activity>(o))
            ++activities;
        else if (std::holds_alternative<End>(o)) {
            CHECK(mode != "cancel" && mode != "upload_cancel" && mode != "untrusted" &&
                  mode != "limit" && mode != "timeout" && mode != "idle_stall" &&
                  mode != "idle_before_head" && mode != "total_progress");
            CHECK(status == (mode == "error" ? 418u : 200u));
            if (mode == "echo" || mode == "error" || mode == "tls" || mode == "reuse")
                CHECK((bytes == std::string("\0\xff\x80", 3)));
            if (mode == "large" || mode == "idle_pause") {
                CHECK(bytes.size() == 100000);
                for (std::size_t i = 0; i < bytes.size(); ++i)
                    CHECK(bytes[i] == static_cast<char>('0' + i % 10));
            }
            if (mode == "sse")
                CHECK(events == 2);
            if (mode == "idle_progress")
                CHECK(events == 1 && activities > 0);
            if (mode == "upload_empty")
                CHECK(bytes.empty());
            if (mode == "upload" || mode == "upload_reuse") {
                std::size_t offset = 0;
                for (auto chunk = reusable.chunks.cbegin(); chunk != reusable.chunks.cend();
                     ++chunk) {
                    CHECK((std::string_view(bytes).substr(offset, chunk->bytes().size()) ==
                           chunk->bytes()));
                    offset += chunk->bytes().size();
                }
                CHECK(bytes.size() == offset);
            }
            if ((mode == "reuse" || mode == "upload_reuse") && ++completed == 1) {
                bytes.clear();
                status = 0;
                auto a = pool->submit(request());
                CHECK(std::holds_alternative<RequestId>(a));
                id.value = std::get<RequestId>(a).value;
                pull();
                return;
            }
            stop();
            return;
        } else if (std::holds_alternative<Cancelled>(o)) {
            CHECK(mode == "cancel" || mode == "upload_cancel");
            stop();
            return;
        } else if (auto* f = std::get_if<Failure>(&o)) {
            std::cerr << "failure " << static_cast<int>(f->kind) << " code " << f->transport_code
                      << " status " << status << "\n";
            CHECK((mode == "limit" && f->kind == FailureKind::limit) ||
                  (mode == "untrusted" && status == 0) ||
                  ((mode == "timeout" || mode == "idle_stall" || mode == "idle_before_head" ||
                    mode == "total_progress") &&
                   f->kind == FailureKind::timeout));
            if (mode == "idle_stall" || mode == "total_progress")
                CHECK(status == 200 && f->extent == SubmissionExtent::headers_received);
            if (mode == "idle_before_head")
                CHECK(status == 0 && f->extent == SubmissionExtent::unknown);
            stop();
            return;
        }
        pull();
    }
    void enqueue() noexcept {
        ff.dispatch(flux_foundry::uv_executor::task_t(
            [port = commands.port()]() noexcept { port->call<&Consumer::begin>(); }));
    }
    void begin() noexcept {
        Request r = request();
        if (mode == "upload") {
            auto expect_invalid = [this](Request candidate) {
                auto refused = pool->submit(transfer::move(candidate));
                auto* f = std::get_if<Failure>(&refused);
                CHECK(f && f->kind == FailureKind::invalid_request &&
                      f->extent == SubmissionExtent::not_connected);
            };
            auto both = r;
            both.body.emplace("flat");
            expect_invalid(transfer::move(both));
            auto unsealed = r;
            unsealed.chunk_body->chunks.push_back({});
            expect_invalid(transfer::move(unsealed));
            auto framing = r;
            framing.headers.push_back({"Content-Length", "1"});
            expect_invalid(transfer::move(framing));
            auto head = r;
            head.method.assign("HEAD");
            expect_invalid(transfer::move(head));
        }
        r.timeout_ms = mode == "timeout" ? 100 : 3000;
        if (mode.starts_with("idle_")) {
            r.timeout_mode = TimeoutMode::network_inactivity;
            r.timeout_ms = 500;
        }
        if (mode == "total_progress")
            r.timeout_ms = 500;
        if (mode == "limit")
            r.max_response_bytes = 1;
        auto a = pool->submit(transfer::move(r));
        CHECK(std::holds_alternative<RequestId>(a));
        id.value = std::get<RequestId>(a).value;
        auto retained = std::make_unique<RefusedPull>();
        auto* original = retained.get();
        CHECK((pool->try_next(RequestId{0}, &retained) == NextAdmission::unknown &&
               retained.get() == original));
        pull();
        CHECK((pool->try_next(id, &retained) == NextAdmission::busy && retained.get() == original));
        CHECK((pool->next(id, ReceiverPin::callback([](auto) noexcept { std::abort(); })) ==
               NextAdmission::busy));
        if (mode != "reuse" && mode != "upload_reuse") {
            pool->retire();
            Request refused{"GET", url, {}, {}};
            CHECK(std::holds_alternative<Failure>(pool->submit(transfer::move(refused))));
        }
        if (mode == "cancel" || mode == "upload_cancel") {
            CHECK((uv_timer_init(loop, &cancel_timer) == 0));
            timer_open = true;
            uv_handle_set_data(pal::native_v1::interop::uv_handle(&cancel_timer), this);
            CHECK((uv_timer_start(
                       &cancel_timer,
                       [](uv_timer_t* timer) noexcept {
                           auto* target = static_cast<Consumer*>(timer->data);
                           CHECK(target->pool->cancel(target->id));
                       },
                       100, 0) == 0));
        }
    }
};
int main(int argc, char** argv) {
    CHECK(argc >= 3);
    std::optional<std::string> socket;
    if (auto const* named = std::getenv("PAL_HTTP_DRIVER_SOCKET"); named && *named)
        socket.emplace(named);
    uv_loop_t loop{};
    CHECK(uv_loop_init(&loop) == 0);
    if (std::string_view(argv[2]) == "socket_refused") {
        // A path that cannot be dialed refuses the pool itself: no pool exists to fall back with.
        auto refused = Pool::create(&loop, 2, std::nullopt, ProxyPolicy::direct, socket);
        CHECK(!refused && refused.status.code == PoolInitCode::socket && !refused.pool);
        CHECK(uv_loop_close(&loop) == 0);
        std::cout << "passed\n";
        return 0;
    }
    {
        auto created =
            Pool::create(&loop, 2, argc >= 4 ? std::optional<std::string>(argv[3]) : std::nullopt,
                         ProxyPolicy::direct, socket);
        CHECK(bool(created));
        Consumer c(transfer::move(created).pool, &loop, argv[2], argv[1]);
        c.enqueue();
        uv_run(&loop, UV_RUN_DEFAULT);
        CHECK(c.ended && c.pool->closed() && c.ff.closed());
        auto retained = std::make_unique<RefusedPull>();
        auto* original = retained.get();
        CHECK((c.pool->try_next(c.id, &retained) == NextAdmission::closed &&
               retained.get() == original));
    }
    CHECK(uv_loop_close(&loop) == 0);
    std::cout << "passed\n";
}
