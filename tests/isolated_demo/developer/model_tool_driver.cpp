#include "pal_native/model_registry.hpp"
#include "ir_test_support.hpp"
#include <portal/extensions/flux_foundry/async.h>
#include <executor/uv_executor.h>
#include <uv.h>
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
        auto created = http::Pool::create(&loop, 4, {}, http::ProxyPolicy::direct);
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
template <class R> R run(uv_loop_t& loop, m::BoundInvocation<R> call) {
    std::optional<R> result;
    std::optional<portal::async_error> error;
    portal::ff::start_invocation(
        std::move(call), [&](flux_foundry::result_t<R, portal::async_error> value) noexcept {
            if (value.has_value())
                result.emplace(std::move(value).value());
            else
                error.emplace(std::move(value).error());
        });
    while (!result && !error)
        uv_run(&loop, UV_RUN_ONCE);
    check(result.has_value());
    return std::move(*result);
}
m::StreamId opened(uv_loop_t& loop, m::BoundService const& service, ir::RequestRef request,
                   std::string id, bool streaming) {
    auto v = run(loop, service.generate({std::move(request), std::move(id), streaming, 3000}));
    auto* opened = std::get_if<m::StreamOpened>(&v);
    check(opened);
    return opened->id;
}
ir::Json observation(m::Observation const& value) {
    if (auto* text = std::get_if<m::TextDelta>(&value))
        return {{"text", text->text}};
    if (auto* reason = std::get_if<m::ReasoningDelta>(&value))
        return {{"reasoning", reason->text}, {"redacted", reason->redacted}};
    if (auto* tool = std::get_if<m::ToolDelta>(&value))
        return {{"tool",
                 {{"call_id", tool->call.call_id},
                  {"name", tool->call.name},
                  {"arguments", tool->call.arguments}}}};
    if (auto* commit = std::get_if<m::ItemCommitted>(&value)) {
        auto kind = commit->kind == m::ItemKind::message     ? "message"
                    : commit->kind == m::ItemKind::reasoning ? "reasoning"
                    : commit->kind == m::ItemKind::tool_call ? "tool_call"
                                                             : "unknown";
        return {{"commit",
                 {{"item_id", commit->item_id},
                  {"kind", kind},
                  {"call_id",
                   commit->tool_call_id ? ir::Json(*commit->tool_call_id) : ir::Json(nullptr)}}}};
    }
    check(std::holds_alternative<m::Activity>(value));
    return nullptr;
}
bool terminal(m::Observation const& value) {
    return std::holds_alternative<m::Completed>(value) ||
           std::holds_alternative<m::Failure>(value) || std::holds_alternative<m::Cancelled>(value);
}
int main(int argc, char** argv) {
    check(argc == 5);
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto request = ir_test::take(ir::decode_request(ir_test::take(ir::parse_json(input)), 1024));
    auto mode = std::string_view(argv[4]);
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    ir::Json output = {{"observations", ir::Json::array()}, {"response", nullptr}};
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto http = flux_foundry::make_lite_ptr<HostHttp>(loop);
        m::Registry registry;
        check(bool(registry.publish(argv[1],
                                    {"endpoint",
                                     "offline",
                                     argv[3],
                                     {argv[2]},
                                     {{"X-Arbitrary", "one"}},
                                     ir::Json::object()},
                                    {m::IoPort<m::HttpIo>(http)})));
        auto service = registry.bind("endpoint");
        check(bool(service));
        if (mode == "refused") {
            auto value = run(loop, service.generate({request, "refused", true, 3000}));
            auto* f = std::get_if<m::Failure>(&value);
            check(f &&
                  (f->kind == m::FailureKind::unsupported ||
                   f->kind == m::FailureKind::invalid_request) &&
                  f->extent == m::Extent::not_submitted);
        } else {
            auto id = opened(loop, service, request, "tool-message", mode != "nonstream");
            m::Observation finish = m::Activity{};
            for (unsigned count = 0; count < 2000; ++count) {
                auto value = run(loop, service.next({id}));
                if (terminal(value)) {
                    finish = std::move(value);
                    break;
                }
                if (auto obs = observation(value); !obs.is_null())
                    output["observations"].push_back(std::move(obs));
                if (mode == "cancel_queued" && std::holds_alternative<m::ToolDelta>(value)) {
                    check(std::holds_alternative<m::CancelSignalled>(
                        run(loop, service.cancel({id}))));
                    finish = run(loop, service.next({id}));
                    break;
                }
            }
            if (mode == "cancel_queued")
                check(std::holds_alternative<m::Cancelled>(finish));
            else if (mode.ends_with("_malformed")) {
                auto* f = std::get_if<m::Failure>(&finish);
                check(f && f->kind == m::FailureKind::protocol &&
                      f->extent == m::Extent::submitted);
            } else {
                auto* done = std::get_if<m::Completed>(&finish);
                check(done);
                auto response = done->response;
                output["response"] = ir_test::take(ir::encode_response(&*response.get()));
                if (mode == "length") {
                    check(response->finish_reason == ir::Finish::length);
                    check(response->message.replay && response->message.replay->source_payload);
                    // The accepted replay is a clean, separately validated payload.
                    // Truncated raw evidence remains diagnostic and is never sent.
                    auto follow = *request.get();
                    auto messages = *follow.messages.get();
                    messages.push_back(response->message);
                    follow.messages =
                        ir_test::take(ir::NativeValues::seal_messages(std::move(messages)));
                    auto follow_ref =
                        ir_test::take(ir::NativeValues::seal_request(std::move(follow)));
                    auto follow_id = opened(loop, service, follow_ref, "accepted", false);
                    m::Observation next;
                    do {
                        next = run(loop, service.next({follow_id}));
                    } while (!terminal(next));
                    check(std::holds_alternative<m::Completed>(next));
                    check(std::holds_alternative<m::Joined>(run(loop, service.close({follow_id}))));
                } else {
                    check(response->finish_reason == ir::Finish::tool_calls);
                    auto follow = *request.get();
                    auto messages = *follow.messages.get();
                    messages.push_back(response->message);
                    ir::Message results;
                    results.role = ir::Role::tool;
                    results.message_id = "results";
                    for (auto const& part : response->message.parts)
                        if (auto* call = std::get_if<ir::ToolCall>(&part)) {
                            ir::ToolResult result;
                            result.call_id = call->call_id;
                            result.name = call->name;
                            result.content = "offline result";
                            results.parts.emplace_back(std::move(result));
                        }
                    check(!results.parts.empty());
                    messages.push_back(std::move(results));
                    follow.messages =
                        ir_test::take(ir::NativeValues::seal_messages(std::move(messages)));
                    auto follow_ref =
                        ir_test::take(ir::NativeValues::seal_request(std::move(follow)));
                    auto follow_id = opened(loop, service, follow_ref, "followup", false);
                    m::Observation next;
                    do {
                        next = run(loop, service.next({follow_id}));
                    } while (!terminal(next));
                    check(std::holds_alternative<m::Completed>(next));
                    check(std::holds_alternative<m::Joined>(run(loop, service.close({follow_id}))));
                    // Native replay must not smuggle a different call or
                    // argument object into the accepted semantic history.
                    auto altered = *follow_ref.get();
                    auto batch = *altered.messages.get();
                    for (auto& part : batch[batch.size() - 2].parts)
                        if (auto* call = std::get_if<ir::ToolCall>(&part)) {
                            call->arguments["injected"] = true;
                            break;
                        }
                    altered.messages =
                        ir_test::take(ir::NativeValues::seal_messages(std::move(batch)));
                    auto rejected =
                        run(loop,
                            service.generate(
                                {ir_test::take(ir::NativeValues::seal_request(std::move(altered))),
                                 "forged", false, 3000}));
                    check(std::get<m::Failure>(rejected).kind == m::FailureKind::unsupported);
                }
            }
            check(std::holds_alternative<m::Joined>(run(loop, service.close({id}))));
        }
        check(bool(registry.retire("endpoint")));
        service = {};
        check(registry.collect_retired().value == 1);
        check(bool(registry.shutdown()));
        http->pool->retire();
        ff.close();
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    check(uv_loop_close(&loop) == 0);
    std::cout << output.dump() << '\n';
}
