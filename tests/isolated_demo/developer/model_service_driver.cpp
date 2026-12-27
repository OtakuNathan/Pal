#include "pal_native/model_registry.hpp"
#include "ir_test_support.hpp"
#include <portal/extensions/flux_foundry/async.h>
#include <executor/uv_executor.h>
#include <uv.h>
#include <dlfcn.h>
#include <iostream>
#include <iterator>
#include <source_location>
#include <thread>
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
    unsigned cancels = 0;
    explicit HostHttp(uv_loop_t& loop) {
        auto created = http::Pool::create(&loop, 4, {}, http::ProxyPolicy::direct);
        check(bool(created));
        pool = std::move(created.pool);
    }
    http::Admission submit(http::Request request) noexcept override {
        return pool->submit(std::move(request));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept override {
        return pool->next(id, std::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept override {
        ++cancels;
        return pool->cancel(id);
    }
};
template <class R> struct Pending {
    std::optional<R> value;
    std::optional<portal::async_error> error;
    bool done = false;
    void wait(uv_loop_t& loop) {
        while (!done)
            uv_run(&loop, UV_RUN_ONCE);
    }
};
template <class R> void start(m::BoundInvocation<R> call, Pending<R>& pending) {
    portal::ff::start_invocation(
        std::move(call), [&pending](flux_foundry::result_t<R, portal::async_error> value) noexcept {
            if (value.has_value())
                pending.value.emplace(std::move(value).value());
            else
                pending.error.emplace(std::move(value).error());
            pending.done = true;
        });
}
template <class R> R run(uv_loop_t& loop, m::BoundInvocation<R> call) {
    Pending<R> p;
    start(std::move(call), p);
    p.wait(loop);
    check(p.value.has_value());
    return std::move(*p.value);
}
void expect_stale(uv_loop_t& loop, m::BoundInvocation<m::GenerateResult> call) {
    Pending<m::GenerateResult> p;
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
m::EndpointConfig config(std::string shape, std::string url) {
    return {
        "endpoint",        "offline", std::move(url), {std::move(shape)}, {{"X-Arbitrary", "one"}},
        ir::Json::object()};
}
m::StreamId opened(uv_loop_t& loop, m::BoundService const& service, ir::RequestRef request,
                   std::string id, bool streaming = false) {
    auto value = run(loop, service.generate({std::move(request), std::move(id), streaming, 3000}));
    check(std::holds_alternative<m::StreamOpened>(value));
    return std::get<m::StreamOpened>(value).id;
}
m::Observation terminal(uv_loop_t& loop, m::BoundService const& service, m::StreamId id,
                        std::optional<m::Observation> first = {},
                        ir::Json* observations = nullptr) {
    for (unsigned i = 0; i < 1000; ++i) {
        auto value = first ? std::move(*first) : run(loop, service.next({id}));
        first.reset();
        if (auto* delta = std::get_if<m::TextDelta>(&value)) {
            check(observations);
            observations->push_back({{"text", delta->text}});
        } else if (auto* item = std::get_if<m::ItemCommitted>(&value)) {
            check(observations && item->kind == m::ItemKind::message);
            observations->push_back({{"item_id", item->item_id}});
        } else if (!std::holds_alternative<m::Activity>(value))
            return value;
    }
    std::abort();
}
int main(int argc, char** argv) {
    check(argc == 5);
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto request = ir_test::take(ir::decode_request(ir_test::take(ir::parse_json(input)), 1024));
    auto mode = std::string_view(argv[4]);
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    ir::Json output = ir::Json::array();
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto first = flux_foundry::make_lite_ptr<HostHttp>(loop),
             second = flux_foundry::make_lite_ptr<HostHttp>(loop);
        m::Registry registry;
        bool stream_case = mode.starts_with("stream_");
        bool anthropic = mode.starts_with("stream_anthropic_");
        bool responses = mode.starts_with("stream_responses_");
        bool gemini = mode.starts_with("stream_gemini_");
        bool item_swap = mode == "stream_responses_gemini_swap";
        bool swapping = mode == "swap" || mode == "stream_swap" || item_swap;
        auto active_image = anthropic ? argv[2] : argv[1];
        auto first_config = config(anthropic   ? "anthropic_messages"
                                   : responses ? "openai_response"
                                   : gemini    ? "gemini_interactions"
                                               : "openai_completion",
                                   argv[3]);
        check(registry.bind("endpoint").status().code == m::RegistryCode::missing);
        check(registry.retire("endpoint").code == m::RegistryCode::missing);
        check(registry.publish("relative-module.so", first_config, {m::IoPort<m::HttpIo>(first)})
                  .code == m::RegistryCode::invalid_path);
        check(bool(registry.publish(active_image, first_config, {m::IoPort<m::HttpIo>(first)})));
        auto old = registry.bind("endpoint");
        check(bool(old));
        // Neither the registry nor a previously bound invocation grants a
        // foreign thread a Lease or access to the module backend.
        std::thread foreign([&] {
            check(registry.bind("endpoint").status().code == m::RegistryCode::wrong_owner);
            check(
                registry.publish(active_image, first_config, {m::IoPort<m::HttpIo>(first)}).code ==
                m::RegistryCode::wrong_owner);
            check(registry.retire("endpoint").code == m::RegistryCode::wrong_owner);
            check(registry.collect_retired().status.code == m::RegistryCode::wrong_owner);
            check(registry.shutdown().status.code == m::RegistryCode::wrong_owner);
            bool refused = false;
            auto operation = old.generate({request, "foreign", false, 3000});
            portal::ff::start_invocation(
                std::move(operation),
                [&](flux_foundry::result_t<m::GenerateResult, portal::async_error>
                        result) noexcept {
                    check(!result.has_value() &&
                          result.error().code == std::errc::operation_not_permitted);
                    refused = true;
                });
            check(refused);
        });
        foreign.join();
        // Wrong shape cannot replace the published generation.
        check(registry
                  .publish(anthropic ? argv[1] : argv[2], first_config,
                           {m::IoPort<m::HttpIo>(second)})
                  .code == m::RegistryCode::abi_mismatch);
        if (mode == "unsupported") {
            auto advanced = *request.get();
            advanced.request_instructions = "unsupported root instructions";
            auto invalid = run(
                loop,
                old.generate({ir_test::take(ir::NativeValues::seal_request(std::move(advanced))),
                              "invalid", true, 3000}));
            check(std::get<m::Failure>(invalid).kind == m::FailureKind::unsupported);
            check(std::get<m::Failure>(run(loop, old.count({request, 3000}))).kind ==
                  m::FailureKind::unsupported);
            check(std::get<m::Failure>(run(loop, old.compact({request, 100, 3000}))).kind ==
                  m::FailureKind::unsupported);
        } else if (mode == "cancel") {
            auto id = opened(loop, old, request, "cancel-message");
            // Wait for the actual response head before cancelling the blocked
            // body observation, not merely an unissued request.
            check(std::holds_alternative<m::Activity>(run(loop, old.next({id}))));
            Pending<m::Observation> pending;
            start(old.next({id}), pending);
            check(std::holds_alternative<m::CancelSignalled>(run(loop, old.cancel({id}))));
            pending.wait(loop);
            check(pending.value && std::holds_alternative<m::Cancelled>(*pending.value));
            check(std::holds_alternative<m::Joined>(run(loop, old.close({id}))));
        } else if (mode == "advanced_response" || mode == "bad_json" || mode == "bad_error_json") {
            auto id = opened(loop, old, request, "advanced-message");
            auto result = terminal(loop, old, id);
            auto* f = std::get_if<m::Failure>(&result);
            check(f && f->extent == m::Extent::submitted);
            check(f->kind ==
                  (mode == "bad_error_json" ? m::FailureKind::provider : m::FailureKind::protocol));
            if (mode != "advanced_response") {
                check(f->ir_error == ir::ErrorKind::syntax && !f->diagnostic.empty());
                if (mode == "bad_error_json")
                    check(f->http_status == 429 && f->provider_detail.is_null());
            }
            check(std::holds_alternative<m::Joined>(run(loop, old.close({id}))));
        } else if (mode == "error") {
            auto id = opened(loop, old, request, "failure-message");
            auto result = terminal(loop, old, id);
            auto* f = std::get_if<m::Failure>(&result);
            check(f && f->kind == m::FailureKind::provider && f->http_status == 429);
            check(f->provider_detail["error"]["code"] == "offline_limit");
            check(std::holds_alternative<m::Joined>(run(loop, old.close({id}))));
        } else if (stream_case && !swapping) {
            auto id = opened(loop, old, request, "stream-message", true);
            ir::Json observed = ir::Json::array();
            if (mode.ends_with("_marker_cancel")) {
                // Wait until the converter has staged its semantic result
                // and initiated physical join, but do not pull the receipt.
                while (!first->cancels) {
                    auto next = run(loop, old.next({id}));
                    check(std::holds_alternative<m::Activity>(next) ||
                          std::holds_alternative<m::TextDelta>(next) ||
                          std::holds_alternative<m::ItemCommitted>(next));
                }
                check(std::holds_alternative<m::CancelSignalled>(run(loop, old.cancel({id}))));
                check(std::holds_alternative<m::Cancelled>(run(loop, old.next({id}))));
            } else if (mode.ends_with("_cancel")) {
                for (;;) {
                    auto next = run(loop, old.next({id}));
                    if (std::holds_alternative<m::TextDelta>(next))
                        break;
                    check(std::holds_alternative<m::Activity>(next));
                }
                Pending<m::Observation> pending;
                start(old.next({id}), pending);
                check(std::holds_alternative<m::CancelSignalled>(run(loop, old.cancel({id}))));
                pending.wait(loop);
                check(pending.value && std::holds_alternative<m::Cancelled>(*pending.value));
            } else {
                auto result = terminal(loop, old, id, {}, &observed);
                if (mode.ends_with("_error") || mode.ends_with("_malformed") ||
                    mode.ends_with("_truncated")) {
                    auto* f = std::get_if<m::Failure>(&result);
                    check(f && f->extent == m::Extent::submitted);
                    check(f->kind == (mode.ends_with("_error") ? m::FailureKind::provider
                                                               : m::FailureKind::protocol));
                    if (mode.ends_with("_malformed") && !responses && !gemini)
                        check(f->ir_error == ir::ErrorKind::syntax && !f->diagnostic.empty());
                    if (mode.ends_with("_error")) {
                        auto const& detail = f->provider_detail;
                        check(detail.contains("error") || detail.contains("response") ||
                              detail.contains("interaction"));
                        if (detail.contains("error"))
                            check(detail.at("error").at("code") == "offline_limit");
                    }
                } else {
                    check(std::holds_alternative<m::Completed>(result));
                    auto response = std::get<m::Completed>(result).response;
                    output.push_back(
                        {{"response", ir_test::take(ir::encode_response(&*response.get()))},
                         {"observations", observed}});
                    // Exact native replay is a typed response value, not a
                    // second JSON boundary. A follow-up reuses that value.
                    auto follow = *request.get();
                    auto messages = *follow.messages.get();
                    messages.push_back(response->message);
                    follow.messages =
                        ir_test::take(ir::NativeValues::seal_messages(std::move(messages)));
                    auto ref = ir_test::take(ir::NativeValues::seal_request(std::move(follow)));
                    auto next_id = opened(loop, old, ref, "followup", false);
                    auto follow_result = terminal(loop, old, next_id);
                    check(std::holds_alternative<m::Completed>(follow_result));
                    check(std::holds_alternative<m::Joined>(run(loop, old.close({next_id}))));
                    // Reject cross-lineage replay before wire submission.
                    if (!response->message.replay) {
                        check((gemini || responses) && mode.ends_with("_empty_length") &&
                              response->message.parts.empty());
                    } else {
                        auto bad = *ref.get();
                        auto batch = *bad.messages.get();
                        batch.back().replay->endpoint_id = "foreign";
                        bad.messages =
                            ir_test::take(ir::NativeValues::seal_messages(std::move(batch)));
                        auto reject =
                            run(loop,
                                old.generate(
                                    {ir_test::take(ir::NativeValues::seal_request(std::move(bad))),
                                     "bad", true, 3000}));
                        check(std::get<m::Failure>(reject).kind == m::FailureKind::unsupported);
                        // A matching lineage alone does not authorize a replay
                        // whose wire content differs from its accepted IR.
                        if (responses || gemini) {
                            auto corrupt = *ref.get();
                            auto items = *corrupt.messages.get();
                            items.back().parts = {ir::Text{"different semantic text"}};
                            corrupt.messages =
                                ir_test::take(ir::NativeValues::seal_messages(std::move(items)));
                            auto denied = run(
                                loop, old.generate({ir_test::take(ir::NativeValues::seal_request(
                                                        std::move(corrupt))),
                                                    "mismatch", true, 3000}));
                            check(std::get<m::Failure>(denied).kind == m::FailureKind::unsupported);
                        }
                    }
                }
            }
            check(std::holds_alternative<m::Joined>(run(loop, old.close({id}))));
        } else {
            auto id = opened(loop, old, request, "old-message", stream_case);
            auto stale = old.generate({request, "stale-message", false, 3000});
            // A native operation is outstanding when a different shape image
            // publishes. It remains pinned under the old generation.
            Pending<m::Observation> pending;
            start(old.next({id}), pending);
            check(bool(registry.publish(
                argv[2], config(item_swap ? "gemini_interactions" : "anthropic_messages", argv[3]),
                {m::IoPort<m::HttpIo>(second)})));
            check(registry.retired_count().value == 1 && registry.collect_retired().value == 0);
            expect_stale(loop, std::move(stale));
            expect_stale(loop, old.generate({request, "new-forbidden", false, 3000}));
            auto replacement = registry.bind("endpoint");
            auto second_id = opened(loop, replacement, request, "new-message", stream_case);
            pending.wait(loop);
            check(pending.value.has_value());
            ir::Json observations = ir::Json::array();
            auto a = terminal(loop, old, id, std::move(pending.value), &observations);
            check(std::holds_alternative<m::Completed>(a));
            output.push_back(
                ir_test::take(ir::encode_response(&*std::get<m::Completed>(a).response.get())));
            check(std::holds_alternative<m::Joined>(run(loop, old.close({id}))));
            old = {};
            check(registry.collect_retired().value == 1);
            unloaded(argv[1]);
            // The native IR value has a core-owned control block, so it is
            // still valid and destructible after its converter image unloads.
            check(std::get<m::Completed>(a).response->message.message_id == "old-message");
            auto draining = registry.shutdown();
            check(bool(draining.status) && !draining.joined);
            check(registry.bind("endpoint").status().code == m::RegistryCode::closed);
            auto b = terminal(loop, replacement, second_id, {}, &observations);
            check(std::holds_alternative<m::Completed>(b));
            output.push_back(
                ir_test::take(ir::encode_response(&*std::get<m::Completed>(b).response.get())));
            check(std::holds_alternative<m::Joined>(run(loop, replacement.close({second_id}))));
            replacement = {};
        }
        if (!swapping) {
            check(bool(registry.retire("endpoint")));
            old = {};
            check(registry.collect_retired().value == 1);
        }
        check(bool(registry.shutdown()));
        unloaded(swapping ? argv[2] : active_image);
        check(registry.publish(argv[1], first_config, {m::IoPort<m::HttpIo>(first)}).code ==
              m::RegistryCode::closed);
        first->pool->retire();
        second->pool->retire();
        ff.close();
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    check(uv_loop_close(&loop) == 0);
    std::cout << output.dump() << '\n';
}
