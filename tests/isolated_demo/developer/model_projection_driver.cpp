#include "pal_native/model_registry.hpp"
#include <portal/extensions/flux_foundry/async.h>
#include <executor/uv_executor.h>
#include <uv.h>
#include <iostream>
#include <algorithm>
#include <chrono>
#include <ctime>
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
struct Storage final : m::WireStorage {
    // Test-only tracking of the identities sealed during this prepare.
    std::vector<http::UploadChunk> new_chunks;
    std::size_t sealed = 0;
    std::optional<std::size_t> refuse_after;
    void reset() {
        new_chunks.clear();
        sealed = 0;
        refuse_after.reset();
    }
    http::UploadChunk seal(std::string bytes) override {
        if (refuse_after && new_chunks.size() >= *refuse_after)
            return {};
        sealed += bytes.size();
        auto chunk = http::Pool::seal_upload_chunk(std::move(bytes));
        new_chunks.push_back(chunk);
        return chunk;
    }
};
struct HostHttp final : m::HttpIo {
    http::Pool pool;
    Storage& storage;
    std::size_t submitted = 0, reused = 0, chunks = 0, admissions = 0;
    bool chunked = false;
    explicit HostHttp(uv_loop_t& loop, Storage& s)
        : pool(loop, 8, {}, http::ProxyPolicy::direct), storage(s) {}
    void reset() {
        submitted = reused = chunks = admissions = 0;
        chunked = false;
        storage.reset();
    }
    http::Admission submit(http::Request r) noexcept override {
        ++admissions;
        chunked = bool(r.chunk_body);
        if (chunked) {
            check(!r.body);
            chunks = r.chunk_body->chunks.size();
            for (auto const& chunk : r.chunk_body->chunks) {
                check(bool(chunk));
                submitted += chunk.bytes().size();
                if (std::find(storage.new_chunks.begin(), storage.new_chunks.end(), chunk) ==
                    storage.new_chunks.end())
                    reused += chunk.bytes().size();
            }
        } else if (r.body)
            submitted = r.body->size();
        return pool.submit(std::move(r));
    }
    http::NextAdmission next(http::RequestId id, http::Receiver& receiver) noexcept override {
        return pool.next(id, receiver);
    }
    bool cancel(http::RequestId id) noexcept override {
        return pool.cancel(id);
    }
    ir::Json metrics() const {
        return {{"sealed", storage.sealed}, {"submitted", submitted}, {"reused", reused},
                {"chunks", chunks},         {"chunked", chunked},     {"admissions", admissions}};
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
void join(uv_loop_t& loop, m::BoundService const& service, m::StreamId id) {
    for (unsigned i = 0; i < 1000; ++i) {
        auto next = run(loop, service.next({id}));
        if (std::holds_alternative<m::Completed>(next)) {
            check(std::holds_alternative<m::Joined>(run(loop, service.close({id}))));
            return;
        }
        check(!std::holds_alternative<m::Failure>(next) &&
              !std::holds_alternative<m::Cancelled>(next));
    }
    check(false);
}
ir::LeftStamp stamp(ir::Json const& value) {
    return {value.at("incarnation").get<std::string>(), value.at("cut").get<std::string>(),
            value.at("revision").get<std::uint64_t>(), value.at("generation").get<std::uint64_t>()};
}
int main(int argc, char** argv) {
    check(argc == 4);
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto steps = ir::parse_json(input);
    check(steps.is_array());
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    ir::Json metrics = ir::Json::array();
    {
        flux_foundry::uv_executor ff(&loop, 64);
        Storage storage;
        HostHttp http(loop, storage);
        m::Registry registry;
        auto config = m::EndpointConfig{
            "endpoint",        "offline", argv[3], {argv[2]}, {{"X-Arbitrary", "one"}},
            ir::Json::object()};
        if (config.shape.value != "openai_completion")
            config.model_options = {{"count_input", true}};
        registry.publish(argv[1], config, {&http, nullptr, &storage});
        auto service = registry.bind("endpoint");
        ir::FrozenLeftRef left;
        std::vector<m::StreamId> pending;
        for (auto& step : steps) {
            http.reset();
            auto action = step.at("action").get<std::string>();
            auto source = left;
            if (action == "seal" || action == "extend" || action == "invalid_extend" ||
                action == "invalid_seal" || action == "bad_projection" ||
                action == "storage_refused") {
                auto batch = ir::decode_messages(std::move(step.at("segment")));
                bool invalid = action == "invalid_extend" || action == "invalid_seal";
                try {
                    source = ir::NativeValues::seal_left(
                        stamp(step.at("stamp")), std::move(batch),
                        action == "extend" || action == "invalid_extend" ? left
                                                                         : ir::FrozenLeftRef{});
                    check(!invalid);
                } catch (ir::SchemaError const&) {
                    check(invalid);
                    metrics.push_back(http.metrics());
                    continue;
                }
                if (action == "storage_refused")
                    storage.refuse_after = 1;
                else if (action != "bad_projection")
                    left = source;
            } else if (action == "full")
                source = {};
            else if (action == "reload") {
                check(pending.empty());
                registry.publish(argv[1], config, {&http, nullptr, &storage});
                service = registry.bind("endpoint");
                check(registry.collect_retired() == 1);
            } else if (action == "no_storage") {
                check(pending.empty());
                registry.publish(argv[1], config, {&http, nullptr, nullptr});
                service = registry.bind("endpoint");
                check(registry.collect_retired() == 1);
            } else
                check(action == "reuse" || action == "count_refused");
            auto ref = ir::decode_request(std::move(step.at("request")));
            auto request = *ref;
            request.left = source;
            auto bound = ir::NativeValues::seal_request(std::move(request));
            std::uint64_t prepare_wall_ns = 0, prepare_cpu_ns = 0;
            if (action == "count_refused") {
                auto counted = run(loop, service.count({bound, 3000}));
                check(std::get<m::Failure>(counted).kind == m::FailureKind::unsupported);
            } else {
                auto wall_start = std::chrono::steady_clock::now();
                auto cpu_start = std::clock();
                auto generated = run(
                    loop,
                    service.generate({bound, "projection", step.value("streaming", false), 3000}));
                prepare_wall_ns =
                    static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                   std::chrono::steady_clock::now() - wall_start)
                                                   .count());
                auto cpu_end = std::clock();
                if (cpu_start != std::clock_t(-1) && cpu_end >= cpu_start)
                    prepare_cpu_ns = static_cast<std::uint64_t>(double(cpu_end - cpu_start) * 1e9 /
                                                                CLOCKS_PER_SEC);
                if (action == "bad_projection" || action == "no_storage" ||
                    action == "storage_refused") {
                    auto* failure = std::get_if<m::Failure>(&generated);
                    check(failure && failure->extent == m::Extent::not_submitted);
                    if (action == "storage_refused")
                        check(failure->kind == m::FailureKind::unavailable &&
                              !failure->diagnostic.empty());
                    else
                        check(failure->kind == m::FailureKind::unsupported);
                } else {
                    auto* opened = std::get_if<m::StreamOpened>(&generated);
                    check(opened);
                    if (step.value("defer", false))
                        pending.push_back(opened->id);
                    else
                        join(loop, service, opened->id);
                }
            }
            auto row = http.metrics();
            row["prepare_wall_ns"] = prepare_wall_ns;
            row["prepare_cpu_ns"] = prepare_cpu_ns;
            metrics.push_back(std::move(row));
        }
        for (auto id : pending)
            join(loop, service, id);
        check(registry.retire("endpoint"));
        service = {};
        check(registry.collect_retired() == 1);
        check(registry.shutdown());
        http.pool.retire();
        ff.close();
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    uv_run(&loop, UV_RUN_DEFAULT);
    check(uv_loop_close(&loop) == 0);
    std::cout << metrics.dump() << '\n';
}
