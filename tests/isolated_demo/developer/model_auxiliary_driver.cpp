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
#include <source_location>
#include <cstdlib>
using namespace pal::native_v1;
namespace m = pal::native_v1::model;
using model_fixture::run;
void check(bool b, std::source_location where) {
    if (!b) {
        std::cerr << "auxiliary check " << where.line() << "\n";
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

struct Storage final {
    std::size_t bytes = 0;
    http::UploadChunk seal(std::string data) {
        bytes += data.size();
        return http::Pool::seal_upload_chunk(transfer::move(data));
    }
};
struct HostHttp final {
    std::unique_ptr<http::Pool> pool;
    std::size_t submitted = 0, chunked = 0;
    explicit HostHttp(uv_loop_t* loop) : pool(model_fixture::make_pool(loop, 8)) {}
    http::Admission submit(http::Request request) noexcept {
        ++submitted;
        if (request.chunk_body)
            ++chunked;
        return pool->submit(transfer::move(request));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin pin) noexcept {
        return pool->next(id, transfer::move(pin));
    }
    bool cancel(http::RequestId id) noexcept {
        return pool->cancel(id);
    }
};
m::Observation finish_aux(uv_loop_t* loop, m::BoundService service, m::AuxPrepareResult prepared) {
    if (auto* cached = std::get_if<m::Counted>(&prepared))
        return *cached;
    auto* opened = std::get_if<m::StreamOpened>(&prepared);
    CHECK(opened != nullptr);
    for (unsigned i = 0; i < 1000; ++i) {
        auto observed = run(loop, service.next({opened->id}));
        if (std::holds_alternative<m::Activity>(observed))
            continue;
        CHECK(std::holds_alternative<m::Counted>(observed) ||
              std::holds_alternative<m::CompactionProposal>(observed) ||
              std::holds_alternative<m::Failure>(observed));
        CHECK((std::holds_alternative<m::Joined>(run(loop, service.close({opened->id})))));
        return observed;
    }
    CHECK(false);
    std::abort();
}
int main(int argc, char** argv) {
    CHECK(argc == 5 || argc == 7);
    auto raw = std::string(std::istreambuf_iterator<char>(std::cin), {});
    auto request = ir_test::take(ir::decode_request(ir_test::take(ir::parse_json(raw))));
    auto shape = std::string(argv[2]), mode = std::string(argv[4]);
    auto config =
        m::EndpointConfig{"endpoint", "offline", argv[3], {shape}, {}, {{"count_input", true}}};
    if (shape == "openai_response")
        wire_json::put(&config.model_options, "compact", true);
    if (argc == 7) {
        config.model_id.assign(argv[5]);
        wire_json::replace(&config.model_options, ir_test::take(ir::parse_json(argv[6])));
    }
    auto split = *request.get();
    if (mode == "split") {
        auto messages = *request->messages.get();
        CHECK(messages.size() >= 3);
        std::vector<ir::Message> left(messages.begin(), messages.begin() + 2);
        for (auto i = left.begin(); i != left.end(); ++i)
            i->prompt_region = ir::Region::stable_system;
        lease::access::make_rw(split.left)
            .assign(ir_test::take(ir::NativeValues::seal_left(
                {"incarnation", "cut", 1, 1},
                ir_test::take(ir::NativeValues::seal_messages(transfer::move(left))))));
        lease::access::make_rw(split.messages)
            .assign(ir_test::take(ir::NativeValues::seal_messages(
                std::vector<ir::Message>(messages.begin() + 2, messages.end()))));
    }
    auto selected = ir_test::take(ir::NativeValues::seal_request(transfer::move(split)));
    uv_loop_t loop{};
    CHECK(uv_loop_init(&loop) == 0);
    ir::Json out = ir::Json::object();
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto io = flux_foundry::make_lite_ptr<HostHttp>(&loop);
        auto storage = flux_foundry::make_lite_ptr<Storage>();
        m::Registry registry;
        auto images = std::filesystem::path(argv[1]).parent_path();
        auto assembly = images / "pal_model_default_assembly.so";
        auto strategy = images / "pal_model_common_strategies.so";
        CHECK((bool(registry.publish_composed(
            assembly, argv[1], strategy, config,
            {m::IoPort<m::HttpIo>(io), {}, m::IoPort<m::WireStorage>(storage)}))));
        auto service = registry.bind("endpoint");
        if (shape == "openai_response") {
            auto described =
                run(&loop, service.prepare_aux({selected, m::AuxKind::describe_compact,
                                                m::CountMode::generation, 0, 3000, true}));
            CHECK(std::holds_alternative<m::CompactionEvidence>(described));
            auto evidence = std::get<m::CompactionEvidence>(transfer::move(described));
            wire_json::put(&out, "covered_prefix", std::exchange(evidence.covered_prefix, {}));
            wire_json::put(&out, "effective_effort",
                           evidence.effective_effort ? ir::Json(*evidence.effective_effort)
                                                     : ir::Json(nullptr));
            CHECK(io->submitted == 0);
        }
        auto count =
            finish_aux(&loop, service,
                       run(&loop, service.prepare_aux({selected, m::AuxKind::count,
                                                       m::CountMode::generation, 0, 3000, true})));
        CHECK(std::holds_alternative<m::Counted>(count));
        wire_json::put(&out, "count", std::get<m::Counted>(count).input_tokens);
        auto repeated = run(&loop, service.count({request, 3000, m::CountMode::generation, true}));
        CHECK(std::holds_alternative<m::Counted>(repeated) &&
              std::get<m::Counted>(repeated).input_tokens == out["count"]);
        CHECK(io->submitted == 1);
        if (shape == "openai_response") {
            auto source =
                run(&loop, service.count({selected, 3000, m::CountMode::compact_source, true}));
            CHECK(std::holds_alternative<m::Counted>(source));
            wire_json::put(&out, "compact_count", std::get<m::Counted>(source).input_tokens);
            if (mode == "split") {
                // Describing a different pending input must not evict the source
                // chunks sealed by Count immediately before the Compact submission.
                auto pending = *request.get();
                auto range = ir_test::take(ir::MessageSlice::select(request->messages, 0, 1));
                lease::access::make_rw(pending.frozen_input)
                    .assign(ir_test::take(ir::NativeValues::seal_input({transfer::move(range)})));
                lease::access::make_rw(pending.messages)
                    .assign(ir_test::take(ir::NativeValues::seal_messages({})));
                auto successor =
                    ir_test::take(ir::NativeValues::seal_request(transfer::move(pending)));
                auto describe = [service](uv_loop_t* owner, auto input) {
                    return run(owner, service.prepare_aux(
                                          {transfer::move(input), m::AuxKind::describe_compact,
                                           m::CountMode::generation, 0, 3000, true}));
                };
                CHECK((std::holds_alternative<m::CompactionEvidence>(describe(&loop, successor))));
                auto before = storage->bytes;
                CHECK((std::holds_alternative<m::CompactionEvidence>(describe(&loop, selected))));
                CHECK(storage->bytes == before);
            }
            auto compact = finish_aux(
                &loop, service,
                run(&loop, service.prepare_aux({selected, m::AuxKind::compact,
                                                m::CountMode::generation, 2000, 3000, true})));
            if (auto* proposal = std::get_if<m::CompactionProposal>(&compact)) {
                wire_json::put(&out, "output", std::exchange(proposal->output, {}));
                wire_json::put(&out, "usage", std::exchange(proposal->usage, {}));
            } else {
                auto failure = std::get<m::Failure>(transfer::move(compact));
                wire_json::put(&out, "failure", static_cast<int>(failure.kind));
                wire_json::put(&out, "extent", static_cast<int>(failure.extent));
                if (failure.ir_error)
                    wire_json::put(&out, "ir_error", static_cast<int>(*failure.ir_error));
            }
        } else {
            CHECK((std::get<m::Failure>(run(&loop, service.compact({selected, 2000, 3000, true})))
                       .kind == m::FailureKind::unsupported));
            CHECK((
                std::get<m::Failure>(
                    run(&loop, service.count({selected, 3000, m::CountMode::compact_source, true})))
                    .kind == m::FailureKind::unsupported));
        }
        wire_json::put(&out, "submitted", io->submitted);
        wire_json::put(&out, "chunked", io->chunked);
        wire_json::put(&out, "sealed", storage->bytes);
        CHECK(bool(registry.retire("endpoint")));
        lease::access::make_rw(service).assign(m::BoundService{});
        CHECK(registry.collect_retired().value == 1);
        CHECK(bool(registry.shutdown()));
        io->pool->retire();
        ff.close();
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    CHECK(uv_loop_close(&loop) == 0);
    std::cout << out.dump() << "\n";
}
