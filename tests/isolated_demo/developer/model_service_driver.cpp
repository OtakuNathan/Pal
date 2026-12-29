#include <pal_native/bind_once.hpp>
#include <pal_native/transfer.hpp>
#include <utility>
#include <lease/lease.hpp>
#include "pal_native/model_registry.hpp"
#include "ir_test_support.hpp"
#include "model_invocation_fixture.hpp"
#include <executor/uv_executor.h>
#include <uv.h>
#include <pal_native/interop/posix/loader/credit.hpp>
#include <iostream>
#include <iterator>
#include <source_location>
#include "fixture_worker.hpp"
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
    unsigned cancels = 0;
    explicit HostHttp(uv_loop_t* loop) : pool(model_fixture::make_pool(loop, 4)) {}
    http::Admission submit(http::Request request) noexcept {
        return pool->submit(transfer::move(request));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept {
        return pool->next(id, transfer::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept {
        ++cancels;
        return pool->cancel(id);
    }
};
using model_fixture::Pending;
void expect_stale(uv_loop_t* loop, m::BoundInvocation<m::GenerateResult> call) {
    Pending<m::GenerateResult> p;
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
m::EndpointConfig config(std::string shape, std::string url) {
    return {"endpoint",
            "offline",
            transfer::move(url),
            {transfer::move(shape)},
            {{"X-Arbitrary", "one"}},
            ir::Json::object()};
}
m::StreamId opened(uv_loop_t* loop, m::BoundService service, ir::RequestRef request, std::string id,
                   bool streaming) {
    auto value =
        run(loop, service.generate({transfer::move(request), transfer::move(id), streaming, 3000}));
    CHECK(std::holds_alternative<m::StreamOpened>(value));
    return std::get<m::StreamOpened>(value).id;
}
m::Observation terminal(uv_loop_t* loop, m::BoundService service, m::StreamId id,
                        std::optional<m::Observation> first, ir::Json* observations) {
    for (unsigned i = 0; i < 1000; ++i) {
        auto value = first ? std::exchange(first, {}).value() : run(loop, service.next({id}));

        if (auto* delta = std::get_if<m::TextDelta>(&value)) {
            CHECK(observations);
            observations->push_back({{"text", delta->text}});
        } else if (auto* item = std::get_if<m::ItemCommitted>(&value)) {
            CHECK(observations && item->kind == m::ItemKind::message);
            observations->push_back({{"item_id", item->item_id}});
        } else if (!std::holds_alternative<m::Activity>(value))
            return value;
    }
    std::abort();
}
int main(int argc, char** argv) {
    CHECK(argc == 5);
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto request = ir_test::take(ir::decode_request(ir_test::take(ir::parse_json(input)), 1024));
    auto mode = std::string_view(argv[4]);
    uv_loop_t loop{};
    CHECK(uv_loop_init(&loop) == 0);
    ir::Json output = ir::Json::array();
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto first = flux_foundry::make_lite_ptr<HostHttp>(&loop),
             second = flux_foundry::make_lite_ptr<HostHttp>(&loop);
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
        CHECK(registry.bind("endpoint").status().code == m::RegistryCode::missing);
        CHECK(registry.retire("endpoint").code == m::RegistryCode::missing);
        CHECK((registry.publish("relative-module.so", first_config, {m::IoPort<m::HttpIo>(first)})
                   .code == m::RegistryCode::invalid_path));
        CHECK((bool(registry.publish(active_image, first_config, {m::IoPort<m::HttpIo>(first)}))));
        auto old = registry.bind("endpoint");
        CHECK(bool(old));
        // Neither the registry nor a previously bound invocation grants a
        // foreign thread a Lease or access to the module backend.
        {
            fixture::Worker foreign(ff_static::bind_once(
                [first_config, active_image = std::string(active_image), first, request,
                 old = lease::access::make_ro<lease::access::shared>(std::as_const(old))](
                    auto registry) noexcept {
                    CHECK(registry->bind("endpoint").status().code == m::RegistryCode::wrong_owner);
                    CHECK((
                        registry->publish(active_image, first_config, {m::IoPort<m::HttpIo>(first)})
                            .code == m::RegistryCode::wrong_owner));
                    CHECK(registry->retire("endpoint").code == m::RegistryCode::wrong_owner);
                    CHECK(registry->collect_retired().status.code == m::RegistryCode::wrong_owner);
                    CHECK(registry->shutdown().status.code == m::RegistryCode::wrong_owner);
                    Pending<m::GenerateResult> denied;
                    denied.start(old->generate({request, "foreign", false, 3000}));
                    CHECK(denied.ready());
                    auto result = denied.take();
                    CHECK(!result.has_value() &&
                          result.error().code == std::errc::operation_not_permitted);
                },
                lease::access::make_rw<lease::access::shared>(registry)));
            foreign.join();
        }
        // Wrong shape cannot replace the published generation.
        CHECK((registry
                   .publish(anthropic ? argv[1] : argv[2], first_config,
                            {m::IoPort<m::HttpIo>(second)})
                   .code == m::RegistryCode::abi_mismatch));
        if (mode == "unsupported") {
            auto advanced = *request.get();
            advanced.request_instructions.assign("unsupported root instructions");
            auto invalid = run(&loop, old.generate({ir_test::take(ir::NativeValues::seal_request(
                                                        transfer::move(advanced))),
                                                    "invalid", true, 3000}));
            CHECK(std::get<m::Failure>(invalid).kind == m::FailureKind::unsupported);
            CHECK((std::get<m::Failure>(run(&loop, old.count({request, 3000}))).kind ==
                   m::FailureKind::unsupported));
            CHECK((std::get<m::Failure>(run(&loop, old.compact({request, 100, 3000}))).kind ==
                   m::FailureKind::unsupported));
        } else if (mode == "cancel") {
            auto id = opened(&loop, old, request, "cancel-message", false);
            // Wait for the actual response head before cancelling the blocked
            // body observation, not merely an unissued request.
            CHECK((std::holds_alternative<m::Activity>(run(&loop, old.next({id})))));
            Pending<m::Observation> pending;
            pending.start(old.next({id}));
            CHECK((std::holds_alternative<m::CancelSignalled>(run(&loop, old.cancel({id})))));
            auto delivery = pending.wait(&loop);
            CHECK(delivery.has_value() && std::holds_alternative<m::Cancelled>(delivery.value()));
            CHECK((std::holds_alternative<m::Joined>(run(&loop, old.close({id})))));
        } else if (mode == "advanced_response" || mode == "bad_json" || mode == "bad_error_json") {
            auto id = opened(&loop, old, request, "advanced-message", false);
            auto result = terminal(&loop, old, id, {}, nullptr);
            auto* f = std::get_if<m::Failure>(&result);
            CHECK(f && f->extent == m::Extent::submitted);
            CHECK(f->kind ==
                  (mode == "bad_error_json" ? m::FailureKind::provider : m::FailureKind::protocol));
            if (mode != "advanced_response") {
                CHECK(f->ir_error == ir::ErrorKind::syntax && !f->diagnostic.empty());
                if (mode == "bad_error_json")
                    CHECK(f->http_status == 429 && f->provider_detail.is_null());
            }
            CHECK((std::holds_alternative<m::Joined>(run(&loop, old.close({id})))));
        } else if (mode == "error") {
            auto id = opened(&loop, old, request, "failure-message", false);
            auto result = terminal(&loop, old, id, {}, nullptr);
            auto* f = std::get_if<m::Failure>(&result);
            CHECK(f && f->kind == m::FailureKind::provider && f->http_status == 429);
            CHECK(f->provider_detail["error"]["code"] == "offline_limit");
            CHECK((std::holds_alternative<m::Joined>(run(&loop, old.close({id})))));
        } else if (stream_case && !swapping) {
            auto id = opened(&loop, old, request, "stream-message", true);
            ir::Json observed = ir::Json::array();
            if (mode.ends_with("_marker_cancel")) {
                // Wait until the converter has staged its semantic result
                // and initiated physical join, but do not pull the receipt.
                while (!first->cancels) {
                    auto next = run(&loop, old.next({id}));
                    CHECK(std::holds_alternative<m::Activity>(next) ||
                          std::holds_alternative<m::TextDelta>(next) ||
                          std::holds_alternative<m::ItemCommitted>(next));
                }
                CHECK((std::holds_alternative<m::CancelSignalled>(run(&loop, old.cancel({id})))));
                CHECK((std::holds_alternative<m::Cancelled>(run(&loop, old.next({id})))));
            } else if (mode.ends_with("_cancel")) {
                for (;;) {
                    auto next = run(&loop, old.next({id}));
                    if (std::holds_alternative<m::TextDelta>(next))
                        break;
                    CHECK(std::holds_alternative<m::Activity>(next));
                }
                Pending<m::Observation> pending;
                pending.start(old.next({id}));
                CHECK((std::holds_alternative<m::CancelSignalled>(run(&loop, old.cancel({id})))));
                auto delivery = pending.wait(&loop);
                CHECK(delivery.has_value() &&
                      std::holds_alternative<m::Cancelled>(delivery.value()));
            } else {
                auto result = terminal(&loop, old, id, {}, &observed);
                if (mode.ends_with("_error") || mode.ends_with("_malformed") ||
                    mode.ends_with("_truncated")) {
                    auto* f = std::get_if<m::Failure>(&result);
                    CHECK(f && f->extent == m::Extent::submitted);
                    CHECK(f->kind == (mode.ends_with("_error") ? m::FailureKind::provider
                                                               : m::FailureKind::protocol));
                    if (mode.ends_with("_malformed") && !responses && !gemini)
                        CHECK(f->ir_error == ir::ErrorKind::syntax && !f->diagnostic.empty());
                    if (mode.ends_with("_error")) {
                        auto detail = lease::access::make_ro(std::as_const(f->provider_detail));
                        CHECK(detail->contains("error") || detail->contains("response") ||
                              detail->contains("interaction"));
                        if (detail->contains("error"))
                            CHECK(detail->at("error").at("code") == "offline_limit");
                    }
                } else {
                    CHECK(std::holds_alternative<m::Completed>(result));
                    auto response = std::get<m::Completed>(result).response;
                    output.push_back(
                        {{"response", ir_test::take(ir::encode_response(&*response.get()))},
                         {"observations", observed}});
                    // Exact native replay is a typed response value, not a
                    // second JSON boundary. A follow-up reuses that value.
                    auto follow = *request.get();
                    auto messages = *follow.messages.get();
                    messages.push_back(response->message);
                    lease::access::make_rw(follow.messages)
                        .assign(ir_test::take(
                            ir::NativeValues::seal_messages(transfer::move(messages))));
                    auto ref =
                        ir_test::take(ir::NativeValues::seal_request(transfer::move(follow)));
                    auto next_id = opened(&loop, old, ref, "followup", false);
                    auto follow_result = terminal(&loop, old, next_id, {}, nullptr);
                    CHECK(std::holds_alternative<m::Completed>(follow_result));
                    CHECK((std::holds_alternative<m::Joined>(run(&loop, old.close({next_id})))));
                    // Reject cross-lineage replay before wire submission.
                    if (!response->message.replay) {
                        CHECK((gemini || responses) && mode.ends_with("_empty_length") &&
                              response->message.parts.empty());
                    } else {
                        auto bad = *ref.get();
                        auto batch = *bad.messages.get();
                        batch.back().replay->endpoint_id.assign("foreign");
                        lease::access::make_rw(bad.messages)
                            .assign(ir_test::take(
                                ir::NativeValues::seal_messages(transfer::move(batch))));
                        auto reject =
                            run(&loop, old.generate({ir_test::take(ir::NativeValues::seal_request(
                                                         transfer::move(bad))),
                                                     "bad", true, 3000}));
                        CHECK(std::get<m::Failure>(reject).kind == m::FailureKind::unsupported);
                        // A matching lineage alone does not authorize a replay
                        // whose wire content differs from its accepted IR.
                        if (responses || gemini) {
                            auto corrupt = *ref.get();
                            auto items = *corrupt.messages.get();
                            items.back().parts.assign({ir::Text{"different semantic text"}});
                            lease::access::make_rw(corrupt.messages)
                                .assign(ir_test::take(
                                    ir::NativeValues::seal_messages(transfer::move(items))));
                            auto denied = run(
                                &loop, old.generate({ir_test::take(ir::NativeValues::seal_request(
                                                         transfer::move(corrupt))),
                                                     "mismatch", true, 3000}));
                            CHECK(std::get<m::Failure>(denied).kind == m::FailureKind::unsupported);
                        }
                    }
                }
            }
            CHECK((std::holds_alternative<m::Joined>(run(&loop, old.close({id})))));
        } else {
            auto id = opened(&loop, old, request, "old-message", stream_case);
            auto stale = old.generate({request, "stale-message", false, 3000});
            // A native operation is outstanding when a different shape image
            // publishes. It remains pinned under the old generation.
            Pending<m::Observation> pending;
            pending.start(old.next({id}));
            CHECK((bool(registry.publish(
                argv[2], config(item_swap ? "gemini_interactions" : "anthropic_messages", argv[3]),
                {m::IoPort<m::HttpIo>(second)}))));
            CHECK(registry.retired_count().value == 1 && registry.collect_retired().value == 0);
            expect_stale(&loop, transfer::move(stale));
            expect_stale(&loop, old.generate({request, "new-forbidden", false, 3000}));
            auto replacement = registry.bind("endpoint");
            auto second_id = opened(&loop, replacement, request, "new-message", stream_case);
            auto delivery = pending.wait(&loop);
            CHECK(delivery.has_value());
            ir::Json observations = ir::Json::array();
            auto a = terminal(&loop, old, id, transfer::move(delivery).value(), &observations);
            CHECK(std::holds_alternative<m::Completed>(a));
            output.push_back(
                ir_test::take(ir::encode_response(&*std::get<m::Completed>(a).response.get())));
            CHECK((std::holds_alternative<m::Joined>(run(&loop, old.close({id})))));
            lease::access::make_rw(old).assign(m::BoundService{});
            CHECK(registry.collect_retired().value == 1);
            unloaded(argv[1]);
            // The native IR value has a core-owned control block, so it is
            // still valid and destructible after its converter image unloads.
            CHECK(std::get<m::Completed>(a).response->message.message_id == "old-message");
            auto draining = registry.shutdown();
            CHECK(bool(draining.status) && !draining.joined);
            CHECK(registry.bind("endpoint").status().code == m::RegistryCode::closed);
            auto b = terminal(&loop, replacement, second_id, {}, &observations);
            CHECK(std::holds_alternative<m::Completed>(b));
            output.push_back(
                ir_test::take(ir::encode_response(&*std::get<m::Completed>(b).response.get())));
            CHECK((std::holds_alternative<m::Joined>(run(&loop, replacement.close({second_id})))));
            lease::access::make_rw(replacement).assign(m::BoundService{});
        }
        if (!swapping) {
            CHECK(bool(registry.retire("endpoint")));
            lease::access::make_rw(old).assign(m::BoundService{});
            CHECK(registry.collect_retired().value == 1);
        }
        CHECK(bool(registry.shutdown()));
        unloaded(swapping ? argv[2] : active_image);
        CHECK((registry.publish(argv[1], first_config, {m::IoPort<m::HttpIo>(first)}).code ==
               m::RegistryCode::closed));
        first->pool->retire();
        second->pool->retire();
        ff.close();
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    CHECK(uv_loop_close(&loop) == 0);
    std::cout << output.dump() << '\n';
}
