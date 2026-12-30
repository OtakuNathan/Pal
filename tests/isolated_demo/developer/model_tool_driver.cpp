#include <pal_native/transfer.hpp>
#include <utility>
#include <lease/lease.hpp>
#include <pal_native/json_write.hpp>
#include "pal_native/model_registry.hpp"
#include "ir_test_support.hpp"
#include "model_invocation_fixture.hpp"
#include <executor/uv_executor.h>
#include <uv.h>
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
    explicit HostHttp(uv_loop_t* loop) : pool(model_fixture::make_pool(loop, 4)) {}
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
m::StreamId opened(uv_loop_t* loop, m::BoundService service, ir::RequestRef request, std::string id,
                   bool streaming) {
    auto v =
        run(loop, service.generate({transfer::move(request), transfer::move(id), streaming, 3000}));
    auto* opened = std::get_if<m::StreamOpened>(&v);
    CHECK(opened);
    return opened->id;
}
struct Observed {
    m::Observation value;
    ir::Json render() const {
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
                      {"call_id", commit->tool_call_id ? ir::Json(*commit->tool_call_id)
                                                       : ir::Json(nullptr)}}}};
        }
        CHECK(std::holds_alternative<m::Activity>(value));
        return nullptr;
    }
    bool terminal() const {
        return std::holds_alternative<m::Completed>(value) ||
               std::holds_alternative<m::Failure>(value) ||
               std::holds_alternative<m::Cancelled>(value);
    }
};
bool completed(uv_loop_t* loop, m::BoundService service, m::StreamId stream) {
    for (;;) {
        Observed item{run(loop, service.next({stream}))};
        if (item.terminal())
            return std::holds_alternative<m::Completed>(item.value);
    }
}
int main(int argc, char** argv) {
    CHECK(argc == 5);
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto request = ir_test::take(ir::decode_request(ir_test::take(ir::parse_json(input)), 1024));
    auto mode = std::string_view(argv[4]);
    uv_loop_t loop{};
    CHECK(uv_loop_init(&loop) == 0);
    ir::Json output = {{"observations", ir::Json::array()}, {"response", nullptr}};
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto http = flux_foundry::make_lite_ptr<HostHttp>(&loop);
        m::Registry registry;
        CHECK((bool(registry.publish(argv[1],
                                     {"endpoint",
                                      "offline",
                                      argv[3],
                                      {argv[2]},
                                      {{"X-Arbitrary", "one"}},
                                      ir::Json::object()},
                                     {m::IoPort<m::HttpIo>(http)}))));
        auto service = registry.bind("endpoint");
        CHECK(bool(service));
        if (mode == "refused") {
            auto value = run(&loop, service.generate({request, "refused", true, 3000}));
            auto* f = std::get_if<m::Failure>(&value);
            CHECK(f &&
                  (f->kind == m::FailureKind::unsupported ||
                   f->kind == m::FailureKind::invalid_request) &&
                  f->extent == m::Extent::not_submitted);
        } else {
            auto id = opened(&loop, service, request, "tool-message", mode != "nonstream");
            m::Observation finish = m::Activity{};
            for (unsigned count = 0; count < 2000; ++count) {
                Observed item{run(&loop, service.next({id}))};
                if (item.terminal()) {
                    lease::access::make_rw(finish).assign(transfer::move(item).value);
                    break;
                }
                if (auto obs = item.render(); !obs.is_null())
                    output["observations"].push_back(transfer::move(obs));
                if (mode == "cancel_queued" && std::holds_alternative<m::ToolDelta>(item.value)) {
                    CHECK((std::holds_alternative<m::CancelSignalled>(
                        run(&loop, service.cancel({id})))));
                    lease::access::make_rw(finish).assign(run(&loop, service.next({id})));
                    break;
                }
            }
            if (mode == "cancel_queued")
                CHECK(std::holds_alternative<m::Cancelled>(finish));
            else if (mode.ends_with("_malformed")) {
                auto* f = std::get_if<m::Failure>(&finish);
                CHECK(f && f->kind == m::FailureKind::protocol &&
                      f->extent == m::Extent::submitted);
            } else {
                auto* done = std::get_if<m::Completed>(&finish);
                CHECK(done);
                auto response = done->response;
                wire_json::put(&output, "response",
                               ir_test::take(ir::encode_response(&*response.get())));
                if (mode == "length") {
                    CHECK(response->finish_reason == ir::Finish::length);
                    CHECK(response->message.replay && response->message.replay->source_payload);
                    // The accepted replay is a clean, separately validated payload.
                    // Truncated raw evidence remains diagnostic and is never sent.
                    auto follow = *request.get();
                    auto messages = *follow.messages.get();
                    messages.push_back(response->message);
                    lease::access::make_rw(follow.messages)
                        .assign(ir_test::take(
                            ir::NativeValues::seal_messages(transfer::move(messages))));
                    auto follow_ref =
                        ir_test::take(ir::NativeValues::seal_request(transfer::move(follow)));
                    auto follow_id = opened(&loop, service, follow_ref, "accepted", false);
                    CHECK((completed(&loop, service, follow_id)));
                    CHECK((
                        std::holds_alternative<m::Joined>(run(&loop, service.close({follow_id})))));
                } else {
                    CHECK(response->finish_reason == ir::Finish::tool_calls);
                    auto follow = *request.get();
                    auto messages = *follow.messages.get();
                    messages.push_back(response->message);
                    ir::Message results;
                    results.role = ir::Role::tool;
                    results.message_id.assign("results");
                    for (auto it = response->message.parts.begin();
                         it != response->message.parts.end(); ++it)
                        if (auto* call = std::get_if<ir::ToolCall>(&*it)) {
                            ir::ToolResult result;
                            result.call_id.assign(call->call_id);
                            result.name.assign(call->name);
                            result.content.assign("offline result");
                            results.parts.emplace_back(transfer::move(result));
                        }
                    CHECK(!results.parts.empty());
                    messages.push_back(transfer::move(results));
                    lease::access::make_rw(follow.messages)
                        .assign(ir_test::take(
                            ir::NativeValues::seal_messages(transfer::move(messages))));
                    auto follow_ref =
                        ir_test::take(ir::NativeValues::seal_request(transfer::move(follow)));
                    auto follow_id = opened(&loop, service, follow_ref, "followup", false);
                    CHECK((completed(&loop, service, follow_id)));
                    CHECK((
                        std::holds_alternative<m::Joined>(run(&loop, service.close({follow_id})))));
                    // Native replay must not smuggle a different call or
                    // argument object into the accepted semantic history.
                    auto altered = *follow_ref.get();
                    auto batch = *altered.messages.get();
                    {
                        auto pos = batch.size() - 2;
                        for (auto it = batch[pos].parts.begin(); it != batch[pos].parts.end(); ++it)
                            if (auto* call = std::get_if<ir::ToolCall>(&*it)) {
                                wire_json::put(&call->arguments, "injected", true);
                                break;
                            }
                    }
                    lease::access::make_rw(altered.messages)
                        .assign(
                            ir_test::take(ir::NativeValues::seal_messages(transfer::move(batch))));
                    auto rejected =
                        run(&loop, service.generate({ir_test::take(ir::NativeValues::seal_request(
                                                         transfer::move(altered))),
                                                     "forged", false, 3000}));
                    CHECK(std::get<m::Failure>(rejected).kind == m::FailureKind::unsupported);
                }
            }
            CHECK((std::holds_alternative<m::Joined>(run(&loop, service.close({id})))));
        }
        CHECK(bool(registry.retire("endpoint")));
        lease::access::make_rw(service).assign(m::BoundService{});
        CHECK(registry.collect_retired().value == 1);
        CHECK(bool(registry.shutdown()));
        http->pool->retire();
        ff.close();
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    CHECK(uv_loop_close(&loop) == 0);
    std::cout << output.dump() << '\n';
}
