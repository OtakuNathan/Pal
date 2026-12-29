#include <pal_native/transfer.hpp>
#include <utility>
#include <lease/lease.hpp>
#include <pal_native/json_write.hpp>
#include "pal_native/model_registry.hpp"
#include "ir_test_support.hpp"
#include "model_invocation_fixture.hpp"
#include <executor/uv_executor.h>
#include <uv.h>
#include <pal_native/interop/posix/loader/credit.hpp>
#include <array>
#include <iostream>
#include <iterator>
#include <source_location>
#include <cstdlib>

using namespace pal::native_v1;
namespace m = pal::native_v1::model;
using model_fixture::run;
void check(bool b, std::source_location loc) {
    if (!b) {
        std::cerr << "check failed " << loc.line() << "\n";
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

struct HostHttp final {
    std::unique_ptr<http::Pool> pool;
    explicit HostHttp(uv_loop_t* loop) : pool(model_fixture::make_pool(loop, 12)) {}
    http::Admission submit(http::Request r) noexcept {
        return pool->submit(transfer::move(r));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept {
        return pool->next(id, transfer::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept {
        return pool->cancel(id);
    }
};
using Pending = model_fixture::Pending<m::CountResult>;
void expect_stale(uv_loop_t* loop, m::BoundInvocation<m::CountResult> call) {
    Pending p;
    p.start(transfer::move(call));
    auto result = p.wait(loop);
    CHECK(!result.has_value() && result.error().code == std::errc::operation_canceled);
}
void unloaded(char const* path) {
#ifdef RTLD_NOLOAD
    interop::Library handle(path, RTLD_NOW | RTLD_NOLOAD);
    CHECK(!handle);
#else
    (void)path;
#endif
}
int main(int argc, char** argv) {
    CHECK(argc == 6);
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto request = ir_test::take(ir::decode_request(ir_test::take(ir::parse_json(input)), 1024));
    auto mode = std::string_view(argv[5]);
    auto config = m::EndpointConfig{"endpoint",
                                    "offline",
                                    argv[4],
                                    {argv[3]},
                                    {{"X-Arbitrary", "one"}},
                                    {{"count_input", true}}};
    if (mode == "disabled" || mode == "unsupported")
        wire_json::replace(&config.model_options, ir::Json::object());
    if (mode == "disabled_explicit")
        wire_json::replace(&config.model_options, {{"count_input", false}});
    if (mode == "bad_option")
        wire_json::replace(&config.model_options, {{"count_input", "yes"}});
    if (mode == "unprojectable") {
        // A model-output step's provider identity is not representable in
        // this counting API. The count must be refused, not underestimated.
        auto r = *request.get();
        auto messages = *r.messages.get();
        for (auto message = messages.begin(); message != messages.end(); ++message)
            if (message->role == ir::Role::assistant) {
                message->replay.emplace(ir::Replay{
                    config.shape,
                    config.endpoint_id,
                    config.model_id,
                    {{"steps",
                      ir::Json::array(
                          {{{"type", "model_output"},
                            {"id", "step-identity"},
                            {"content", ir::Json::array(
                                            {{{"type", "text"}, {"text", "previous reply"}}})}}})}},
                    {}});
                break;
            }
        lease::access::make_rw(r.messages)
            .assign(ir_test::take(ir::NativeValues::seal_messages(transfer::move(messages))));
        lease::access::make_rw(request).assign(
            ir_test::take(ir::NativeValues::seal_request(transfer::move(r))));
    }
    uv_loop_t loop{};
    CHECK(uv_loop_init(&loop) == 0);
    ir::Json result = nullptr;
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto first = flux_foundry::make_lite_ptr<HostHttp>(&loop),
             second = flux_foundry::make_lite_ptr<HostHttp>(&loop);
        m::Registry registry;
        if (mode == "bad_option") {
            CHECK((registry.publish(argv[1], config, {m::IoPort<m::HttpIo>(first)}).code ==
                   m::RegistryCode::bind_refused));
            CHECK(!registry.bind("endpoint") && registry.shutdown());
        } else {
            CHECK((bool(registry.publish(argv[1], config, {m::IoPort<m::HttpIo>(first)}))));
            auto service = registry.bind("endpoint");
            CHECK(bool(service));
            if (mode == "retire") {
                auto prepared = service.count({request, 3000});
                Pending pending;
                pending.start(service.count({request, 3000}));
                CHECK(!pending.ready());
                CHECK((bool(registry.publish(
                    argv[2],
                    {"endpoint", "offline", argv[4], {"openai_completion"}, {}, ir::Json::object()},
                    {m::IoPort<m::HttpIo>(second)}))));
                CHECK(registry.retired_count().value == 1 && registry.collect_retired().value == 0);
                expect_stale(&loop, transfer::move(prepared));
                expect_stale(&loop, service.count({request, 3000}));
                auto delivery = pending.wait(&loop);
                CHECK(delivery.has_value() &&
                      std::get<m::Counted>(delivery.value()).input_tokens == 17);
                lease::access::make_rw(service).assign(m::BoundService{});
                CHECK(registry.collect_retired().value == 1);
                unloaded(argv[1]);
                CHECK(bool(registry.shutdown()));
                unloaded(argv[2]);
                wire_json::replace(&result, 17);
            } else if (mode == "capacity") {
                std::array<Pending, 8> pending;
                for (auto p = pending.begin(); p != pending.end(); ++p)
                    p->start(service.count({request, 3000}));
                auto refused = run(&loop, service.count({request, 3000}));
                auto* f = std::get_if<m::Failure>(&refused);
                CHECK(f && f->kind == m::FailureKind::unavailable &&
                      f->extent == m::Extent::not_submitted);
                for (auto p = pending.begin(); p != pending.end(); ++p) {
                    auto delivery = p->wait(&loop);
                    CHECK(delivery.has_value() &&
                          std::get<m::Counted>(delivery.value()).input_tokens == 17);
                }
                // The last joined count is cached. A different exact wire still
                // needs a real newly admitted operation after the slots are free.
                CHECK((
                    std::get<m::Counted>(run(&loop, service.count({request, 3000}))).input_tokens ==
                    17));
                auto changed = *request.get();
                auto messages = *changed.messages.get();
                auto* tail = std::get_if<ir::Text>(&messages.back().parts.back());
                CHECK(tail != nullptr);
                tail->text += " capacity retry";
                lease::access::make_rw(changed.messages)
                    .assign(
                        ir_test::take(ir::NativeValues::seal_messages(transfer::move(messages))));
                wire_json::replace(
                    &result,
                    std::get<m::Counted>(
                        run(&loop, service.count({ir_test::take(ir::NativeValues::seal_request(
                                                      transfer::move(changed))),
                                                  3000})))
                        .input_tokens);
            } else {
                auto value = run(&loop, service.count({request, mode == "timeout" ? 100u : 3000u}));
                if (mode == "success" || mode == "zero") {
                    wire_json::replace(&result, std::get<m::Counted>(value).input_tokens);
                    CHECK(result == (mode == "zero" ? 0 : 17));
                } else {
                    auto* f = std::get_if<m::Failure>(&value);
                    CHECK(f);
                    if (mode == "unprojectable")
                        CHECK(
                            f->diagnostic ==
                            "interaction count cannot project step field at input[1] type=model_output");
                    if (mode == "disabled" || mode == "disabled_explicit" ||
                        mode == "unsupported" || mode == "unprojectable")
                        CHECK(f->kind == m::FailureKind::unsupported &&
                              f->extent == m::Extent::not_submitted);
                    else if (mode == "error" || mode == "json_error") {
                        CHECK(f->kind == m::FailureKind::provider &&
                              f->extent == m::Extent::submitted);
                        CHECK(f->provider_detail.at("error").at("code") == "offline_limit");
                        if (mode == "error")
                            CHECK(f->http_status == 429);
                    } else if (mode == "bad_json" || mode == "bad_error_json") {
                        CHECK(f->kind == (mode == "bad_error_json" ? m::FailureKind::provider
                                                                   : m::FailureKind::protocol));
                        CHECK(f->extent == m::Extent::submitted &&
                              f->ir_error == ir::ErrorKind::syntax && !f->diagnostic.empty());
                        if (mode == "bad_error_json")
                            CHECK(f->http_status == 429 && f->provider_detail.is_null());
                    } else if (mode == "timeout")
                        CHECK(f->kind == m::FailureKind::transport);
                    else
                        CHECK(f->kind == m::FailureKind::protocol &&
                              f->extent == m::Extent::submitted);
                }
            }
            if (mode != "retire") {
                CHECK(bool(registry.retire("endpoint")));
                lease::access::make_rw(service).assign(m::BoundService{});
                CHECK(registry.collect_retired().value == 1);
                CHECK(bool(registry.shutdown()));
                unloaded(argv[1]);
            }
        }
        first->pool->retire();
        second->pool->retire();
        ff.close();
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    CHECK(uv_loop_close(&loop) == 0);
    std::cout << result.dump() << '\n';
}
