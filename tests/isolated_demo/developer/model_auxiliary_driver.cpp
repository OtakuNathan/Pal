#include "pal_native/model_registry.hpp"
#include "ir_test_support.hpp"
#include <portal/extensions/flux_foundry/async.h>
#include <executor/uv_executor.h>
#include <uv.h>
#include <iostream>
#include <source_location>
#include <cstdlib>
using namespace pal::native_v1;
namespace m = pal::native_v1::model;
void check(bool b, std::source_location where = std::source_location::current()) {
    if (!b) {
        std::cerr << "auxiliary check " << where.line() << "\n";
        std::abort();
    }
}
struct Storage final : m::WireStorage {
    std::size_t bytes = 0;
    http::UploadChunk seal(std::string data) override {
        bytes += data.size();
        return http::Pool::seal_upload_chunk(std::move(data));
    }
};
struct HostHttp final : m::HttpIo {
    std::unique_ptr<http::Pool> pool;
    std::size_t submitted = 0, chunked = 0;
    explicit HostHttp(uv_loop_t& loop) {
        auto created = http::Pool::create(&loop, 8, {}, http::ProxyPolicy::direct);
        check(bool(created));
        pool = std::move(created.pool);
    }
    http::Admission submit(http::Request request) noexcept override {
        ++submitted;
        if (request.chunk_body)
            ++chunked;
        return pool->submit(std::move(request));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin pin) noexcept override {
        return pool->next(id, std::move(pin));
    }
    bool cancel(http::RequestId id) noexcept override {
        return pool->cancel(id);
    }
};
template <class R> R run(uv_loop_t& loop, m::BoundInvocation<R> invocation) {
    std::optional<R> result;
    std::optional<portal::async_error> error;
    portal::ff::start_invocation(
        std::move(invocation), [&](flux_foundry::result_t<R, portal::async_error> value) noexcept {
            if (value.has_value())
                result.emplace(std::move(value).value());
            else
                error.emplace(std::move(value).error());
        });
    while (!result && !error)
        uv_run(&loop, UV_RUN_ONCE);
    check(bool(result));
    return std::move(*result);
}
m::Observation finish_aux(uv_loop_t& loop, m::BoundService const& service,
                          m::AuxPrepareResult prepared) {
    if (auto* cached = std::get_if<m::Counted>(&prepared))
        return *cached;
    auto* opened = std::get_if<m::StreamOpened>(&prepared);
    check(opened != nullptr);
    for (unsigned i = 0; i < 1000; ++i) {
        auto observed = run(loop, service.next({opened->id}));
        if (std::holds_alternative<m::Activity>(observed))
            continue;
        check(std::holds_alternative<m::Counted>(observed) ||
              std::holds_alternative<m::CompactionProposal>(observed) ||
              std::holds_alternative<m::Failure>(observed));
        check(std::holds_alternative<m::Joined>(run(loop, service.close({opened->id}))));
        return observed;
    }
    check(false);
    std::abort();
}
int main(int argc, char** argv) {
    check(argc == 5 || argc == 7);
    auto raw = std::string(std::istreambuf_iterator<char>(std::cin), {});
    auto request = ir_test::take(ir::decode_request(ir_test::take(ir::parse_json(raw))));
    auto shape = std::string(argv[2]), mode = std::string(argv[4]);
    auto config =
        m::EndpointConfig{"endpoint", "offline", argv[3], {shape}, {}, {{"count_input", true}}};
    if (shape == "openai_response")
        config.model_options["compact"] = true;
    if (argc == 7) {
        config.model_id = argv[5];
        config.model_options = ir_test::take(ir::parse_json(argv[6]));
    }
    auto split = *request.get();
    if (mode == "split") {
        auto messages = *request->messages.get();
        check(messages.size() >= 3);
        std::vector<ir::Message> left(messages.begin(), messages.begin() + 2);
        for (auto& message : left)
            message.prompt_region = ir::Region::stable_system;
        split.left = ir_test::take(ir::NativeValues::seal_left(
            {"incarnation", "cut", 1, 1},
            ir_test::take(ir::NativeValues::seal_messages(std::move(left)))));
        split.messages = ir_test::take(ir::NativeValues::seal_messages(
            std::vector<ir::Message>(messages.begin() + 2, messages.end())));
    }
    auto selected = ir_test::take(ir::NativeValues::seal_request(std::move(split)));
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    ir::Json out = ir::Json::object();
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto io = flux_foundry::make_lite_ptr<HostHttp>(loop);
        auto storage = flux_foundry::make_lite_ptr<Storage>();
        m::Registry registry;
        auto images = std::filesystem::path(argv[1]).parent_path();
        auto assembly = images / "pal_model_default_assembly.so";
        auto strategy = images / "pal_model_common_strategies.so";
        check(bool(registry.publish_composed(
            assembly, argv[1], strategy, config,
            {m::IoPort<m::HttpIo>(io), {}, m::IoPort<m::WireStorage>(storage)})));
        auto service = registry.bind("endpoint");
        if (shape == "openai_response") {
            auto described =
                run(loop, service.prepare_aux({selected, m::AuxKind::describe_compact,
                                               m::CountMode::generation, 0, 3000, true}));
            check(std::holds_alternative<m::CompactionEvidence>(described));
            auto evidence = std::move(std::get<m::CompactionEvidence>(described));
            out["covered_prefix"] = std::move(evidence.covered_prefix);
            out["effective_effort"] = evidence.effective_effort
                                          ? ir::Json(*evidence.effective_effort)
                                          : ir::Json(nullptr);
            check(io->submitted == 0);
        }
        auto count =
            finish_aux(loop, service,
                       run(loop, service.prepare_aux({selected, m::AuxKind::count,
                                                      m::CountMode::generation, 0, 3000, true})));
        check(std::holds_alternative<m::Counted>(count));
        out["count"] = std::get<m::Counted>(count).input_tokens;
        auto repeated = run(loop, service.count({request, 3000, m::CountMode::generation, true}));
        check(std::holds_alternative<m::Counted>(repeated) &&
              std::get<m::Counted>(repeated).input_tokens == out["count"]);
        check(io->submitted == 1);
        if (shape == "openai_response") {
            auto source =
                run(loop, service.count({selected, 3000, m::CountMode::compact_source, true}));
            check(std::holds_alternative<m::Counted>(source));
            out["compact_count"] = std::get<m::Counted>(source).input_tokens;
            if (mode == "split") {
                // Describing a different pending input must not evict the source
                // chunks sealed by Count immediately before the Compact submission.
                auto pending = *request.get();
                auto range = ir_test::take(ir::MessageSlice::select(request->messages, 0, 1));
                pending.frozen_input =
                    ir_test::take(ir::NativeValues::seal_input({std::move(range)}));
                pending.messages = ir_test::take(ir::NativeValues::seal_messages({}));
                auto successor = ir_test::take(ir::NativeValues::seal_request(std::move(pending)));
                auto describe = [&](auto input) {
                    return run(loop,
                               service.prepare_aux({std::move(input), m::AuxKind::describe_compact,
                                                    m::CountMode::generation, 0, 3000, true}));
                };
                check(std::holds_alternative<m::CompactionEvidence>(describe(successor)));
                auto before = storage->bytes;
                check(std::holds_alternative<m::CompactionEvidence>(describe(selected)));
                check(storage->bytes == before);
            }
            auto compact = finish_aux(
                loop, service,
                run(loop, service.prepare_aux({selected, m::AuxKind::compact,
                                               m::CountMode::generation, 2000, 3000, true})));
            if (auto* proposal = std::get_if<m::CompactionProposal>(&compact)) {
                out["output"] = std::move(proposal->output);
                out["usage"] = std::move(proposal->usage);
            } else {
                auto failure = std::get<m::Failure>(std::move(compact));
                out["failure"] = static_cast<int>(failure.kind);
                out["extent"] = static_cast<int>(failure.extent);
                if (failure.ir_error)
                    out["ir_error"] = static_cast<int>(*failure.ir_error);
            }
        } else {
            check(std::get<m::Failure>(run(loop, service.compact({selected, 2000, 3000, true})))
                      .kind == m::FailureKind::unsupported);
            check(
                std::get<m::Failure>(
                    run(loop, service.count({selected, 3000, m::CountMode::compact_source, true})))
                    .kind == m::FailureKind::unsupported);
        }
        out["submitted"] = io->submitted;
        out["chunked"] = io->chunked;
        out["sealed"] = storage->bytes;
        check(bool(registry.retire("endpoint")));
        service = {};
        check(registry.collect_retired().value == 1);
        check(bool(registry.shutdown()));
        io->pool->retire();
        ff.close();
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    check(uv_loop_close(&loop) == 0);
    std::cout << out.dump() << "\n";
}
