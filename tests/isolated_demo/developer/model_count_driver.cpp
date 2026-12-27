#include "pal_native/model_registry.hpp"
#include "ir_test_support.hpp"
#include <portal/extensions/flux_foundry/async.h>
#include <executor/uv_executor.h>
#include <uv.h>
#include <dlfcn.h>
#include <array>
#include <iostream>
#include <iterator>
#include <source_location>
#include <cstdlib>

using namespace pal::native_v1;
namespace m = pal::native_v1::model;
void check(bool b, std::source_location loc = std::source_location::current()) {
    if (!b) {
        std::cerr << "check failed " << loc.line() << "\n";
        std::abort();
    }
}
struct HostHttp final : m::HttpIo {
    std::unique_ptr<http::Pool> pool;
    explicit HostHttp(uv_loop_t& loop) {
        auto created = http::Pool::create(&loop, 12, {}, http::ProxyPolicy::direct);
        check(bool(created));
        pool = std::move(created.pool);
    }
    http::Admission submit(http::Request r) noexcept override {
        return pool->submit(std::move(r));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept override {
        return pool->next(id, std::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept override {
        return pool->cancel(id);
    }
};
struct Pending {
    std::optional<m::CountResult> value;
    std::optional<portal::async_error> error;
    bool done = false;
    void wait(uv_loop_t& loop) {
        while (!done)
            uv_run(&loop, UV_RUN_ONCE);
    }
};
void start(m::BoundInvocation<m::CountResult> call, Pending& pending) {
    portal::ff::start_invocation(
        std::move(call),
        [&pending](flux_foundry::result_t<m::CountResult, portal::async_error> value) noexcept {
            if (value.has_value())
                pending.value.emplace(std::move(value).value());
            else
                pending.error.emplace(std::move(value).error());
            pending.done = true;
        });
}
m::CountResult run(uv_loop_t& loop, m::BoundInvocation<m::CountResult> call) {
    Pending p;
    start(std::move(call), p);
    p.wait(loop);
    check(p.value.has_value());
    return std::move(*p.value);
}
void expect_stale(uv_loop_t& loop, m::BoundInvocation<m::CountResult> call) {
    Pending p;
    start(std::move(call), p);
    p.wait(loop);
    check(p.error && p.error->code == std::errc::operation_canceled);
}
void unloaded(char const* path) {
#ifdef RTLD_NOLOAD
    auto handle = ::dlopen(path, RTLD_NOW | RTLD_NOLOAD);
    if (handle)
        ::dlclose(handle);
    check(!handle);
#else
    (void)path;
#endif
}
int main(int argc, char** argv) {
    check(argc == 6);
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
        config.model_options = ir::Json::object();
    if (mode == "disabled_explicit")
        config.model_options = {{"count_input", false}};
    if (mode == "bad_option")
        config.model_options = {{"count_input", "yes"}};
    if (mode == "unprojectable") {
        // A model-output step's provider identity is not representable in
        // this counting API. The count must be refused, not underestimated.
        auto r = *request.get();
        auto messages = *r.messages.get();
        for (auto& message : messages)
            if (message.role == ir::Role::assistant) {
                message.replay = ir::Replay{
                    config.shape,
                    config.endpoint_id,
                    config.model_id,
                    {{"steps",
                      ir::Json::array(
                          {{{"type", "model_output"},
                            {"id", "step-identity"},
                            {"content", ir::Json::array(
                                            {{{"type", "text"}, {"text", "previous reply"}}})}}})}},
                    {}};
                break;
            }
        r.messages = ir_test::take(ir::NativeValues::seal_messages(std::move(messages)));
        request = ir_test::take(ir::NativeValues::seal_request(std::move(r)));
    }
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    ir::Json result = nullptr;
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto first = flux_foundry::make_lite_ptr<HostHttp>(loop),
             second = flux_foundry::make_lite_ptr<HostHttp>(loop);
        m::Registry registry;
        if (mode == "bad_option") {
            check(registry.publish(argv[1], config, {m::IoPort<m::HttpIo>(first)}).code ==
                  m::RegistryCode::bind_refused);
            check(!registry.bind("endpoint") && registry.shutdown());
        } else {
            check(bool(registry.publish(argv[1], config, {m::IoPort<m::HttpIo>(first)})));
            auto service = registry.bind("endpoint");
            check(bool(service));
            if (mode == "retire") {
                auto prepared = service.count({request, 3000});
                Pending pending;
                start(service.count({request, 3000}), pending);
                check(!pending.done);
                check(bool(registry.publish(
                    argv[2],
                    {"endpoint", "offline", argv[4], {"openai_completion"}, {}, ir::Json::object()},
                    {m::IoPort<m::HttpIo>(second)})));
                check(registry.retired_count().value == 1 && registry.collect_retired().value == 0);
                expect_stale(loop, std::move(prepared));
                expect_stale(loop, service.count({request, 3000}));
                pending.wait(loop);
                check(pending.value && std::get<m::Counted>(*pending.value).input_tokens == 17);
                service = {};
                check(registry.collect_retired().value == 1);
                unloaded(argv[1]);
                check(bool(registry.shutdown()));
                unloaded(argv[2]);
                result = 17;
            } else if (mode == "capacity") {
                std::array<Pending, 8> pending;
                for (auto& p : pending)
                    start(service.count({request, 3000}), p);
                auto refused = run(loop, service.count({request, 3000}));
                auto* f = std::get_if<m::Failure>(&refused);
                check(f && f->kind == m::FailureKind::unavailable &&
                      f->extent == m::Extent::not_submitted);
                for (auto& p : pending) {
                    p.wait(loop);
                    check(p.value && std::get<m::Counted>(*p.value).input_tokens == 17);
                }
                // The last joined count is cached. A different exact wire still
                // needs a real newly admitted operation after the slots are free.
                check(
                    std::get<m::Counted>(run(loop, service.count({request, 3000}))).input_tokens ==
                    17);
                auto changed = *request.get();
                auto messages = *changed.messages.get();
                auto* tail = std::get_if<ir::Text>(&messages.back().parts.back());
                check(tail != nullptr);
                tail->text += " capacity retry";
                changed.messages =
                    ir_test::take(ir::NativeValues::seal_messages(std::move(messages)));
                result = std::get<m::Counted>(
                             run(loop, service.count({ir_test::take(ir::NativeValues::seal_request(
                                                          std::move(changed))),
                                                      3000})))
                             .input_tokens;
            } else {
                auto value = run(loop, service.count({request, mode == "timeout" ? 100u : 3000u}));
                if (mode == "success" || mode == "zero") {
                    result = std::get<m::Counted>(value).input_tokens;
                    check(result == (mode == "zero" ? 0 : 17));
                } else {
                    auto* f = std::get_if<m::Failure>(&value);
                    check(f);
                    if (mode == "unprojectable")
                        check(
                            f->diagnostic ==
                            "interaction count cannot project step field at input[1] type=model_output");
                    if (mode == "disabled" || mode == "disabled_explicit" ||
                        mode == "unsupported" || mode == "unprojectable")
                        check(f->kind == m::FailureKind::unsupported &&
                              f->extent == m::Extent::not_submitted);
                    else if (mode == "error" || mode == "json_error") {
                        check(f->kind == m::FailureKind::provider &&
                              f->extent == m::Extent::submitted);
                        check(f->provider_detail.at("error").at("code") == "offline_limit");
                        if (mode == "error")
                            check(f->http_status == 429);
                    } else if (mode == "bad_json" || mode == "bad_error_json") {
                        check(f->kind == (mode == "bad_error_json" ? m::FailureKind::provider
                                                                   : m::FailureKind::protocol));
                        check(f->extent == m::Extent::submitted &&
                              f->ir_error == ir::ErrorKind::syntax && !f->diagnostic.empty());
                        if (mode == "bad_error_json")
                            check(f->http_status == 429 && f->provider_detail.is_null());
                    } else if (mode == "timeout")
                        check(f->kind == m::FailureKind::transport);
                    else
                        check(f->kind == m::FailureKind::protocol &&
                              f->extent == m::Extent::submitted);
                }
            }
            if (mode != "retire") {
                check(bool(registry.retire("endpoint")));
                service = {};
                check(registry.collect_retired().value == 1);
                check(bool(registry.shutdown()));
                unloaded(argv[1]);
            }
        }
        first->pool->retire();
        second->pool->retire();
        ff.close();
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    check(uv_loop_close(&loop) == 0);
    std::cout << result.dump() << '\n';
}
