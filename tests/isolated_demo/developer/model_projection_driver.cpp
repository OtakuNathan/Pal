#include "../../../src/model/closed_input.hpp"
#include "pal_native/model_registry.hpp"
#include "pal_native/wire_diagnostics.hpp"
#include "ir_test_support.hpp"
#include "anthropic_cache_test_support.hpp"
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
#include <limits>

using namespace pal::native_v1;
namespace m = pal::native_v1::model;
void check(bool b, std::source_location loc = std::source_location::current()) {
    if (!b) {
        std::cerr << "check failed " << loc.line() << "\n";
        std::abort();
    }
}
std::string diagnostic_hex(ir::WireHash const& value) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(value.size() * 2);
    for (auto byte : value) {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}
ir::Json describe(ir::WireDescriptionRef const& value) {
    auto exported = value->read([](ir::WireDescriptionData const& data) {
        ir::WireDescriptionExport result{
            {data.components, data.parameters, data.count, data.non_dynamic}, {}};
        result.units.reserve(data.count);
        for (auto const& slice : data.slices)
            for (auto i = slice.begin; i < slice.end; ++i)
                result.units.push_back(slice.at(i));
        return result;
    });
    constexpr std::string_view names[] = {"stable", "history", "dynamic", "unknown", "tools"};
    ir::Json units = ir::Json::array(), components = ir::Json::object();
    for (auto const& unit : exported.units)
        units.push_back(ir::Json::array({names[static_cast<unsigned>(unit.region)],
                                         diagnostic_hex(unit.digest.hash), unit.digest.bytes}));
    for (std::size_t i = 0; i < exported.summary.components.size(); ++i) {
        auto const& d = exported.summary.components[i];
        components[std::string(names[i])] = {{"hash", diagnostic_hex(d.hash)}, {"bytes", d.bytes}};
    }
    return {{"_items", std::move(units)},
            {"components", std::move(components)},
            {"parameters_hash", diagnostic_hex(exported.summary.parameters)}};
}
struct Storage final : m::IndexedWireStorage {
    std::vector<std::pair<http::UploadChunk, std::vector<std::size_t>>> runs;
    bool record = false;
    void closed_run(http::UploadChunk pin, std::vector<std::size_t> ends) override {
        if (record)
            runs.emplace_back(std::move(pin), std::move(ends));
    }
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
    std::unique_ptr<http::Pool> pool;
    flux_foundry::lite_ptr<Storage> storage;
    std::size_t submitted = 0, reused = 0, chunks = 0, admissions = 0;
    bool chunked = false, capture_prefix = false;
    ir::Json prefix_chunks = ir::Json::array();
    explicit HostHttp(uv_loop_t& loop, flux_foundry::lite_ptr<Storage> s) : storage(std::move(s)) {
        auto created = http::Pool::create(&loop, 8, {}, http::ProxyPolicy::direct);
        check(bool(created));
        pool = std::move(created.pool);
    }
    void reset() {
        submitted = reused = chunks = admissions = 0;
        chunked = false;
        capture_prefix = false;
        prefix_chunks = ir::Json::array();
        storage->reset();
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
                if (std::none_of(
                        storage->new_chunks.begin(), storage->new_chunks.end(),
                        [&](auto const& created) { return chunk.shares_backing(created); })) {
                    reused += chunk.bytes().size();
                    if (capture_prefix) {
                        for (auto const& [pin, ends] : storage->runs)
                            if (chunk.shares_backing(pin))
                                prefix_chunks.push_back(
                                    {{"wire", std::string(chunk.bytes())}, {"ends", ends}});
                    }
                }
            }
        } else if (r.body)
            submitted = r.body->size();
        return pool->submit(std::move(r));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept override {
        return pool->next(id, std::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept override {
        return pool->cancel(id);
    }
    ir::Json metrics() const {
        return {{"sealed", storage->sealed}, {"submitted", submitted}, {"reused", reused},
                {"chunks", chunks},          {"chunked", chunked},     {"admissions", admissions}};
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
m::Joined join(uv_loop_t& loop, m::BoundService const& service, m::StreamId id,
               bool expect_failure = false, bool accept = false, bool cancel_joined = false,
               bool expect_private_replay = false) {
    for (unsigned i = 0; i < 1000; ++i) {
        auto next = run(loop, service.next({id}));
        if (std::holds_alternative<m::Completed>(next) ||
            std::holds_alternative<m::Failure>(next)) {
            check(std::holds_alternative<m::Failure>(next) == expect_failure);
            if (expect_private_replay) {
                auto* completed = std::get_if<m::Completed>(&next);
                check(completed && completed->response &&
                      completed->response->finish_reason == ir::Finish::length);
                auto const& message = completed->response->message;
                check(message.controls.recovery_replay == ir::RecoveryReplay::preserve &&
                      message.replay);
                check(!message.metadata.contains("preserve_replay_for_output_recovery"));
                check(ir::MessageView(lease::access::make_ro(std::as_const(message)),
                                      ir::MetadataSelection::model)
                          .metadata.size() == 0);
                check(ir_test::take(ir::encode_message(
                          &message))["metadata"]["preserve_replay_for_output_recovery"] == true);
            }
            if (cancel_joined)
                check(std::holds_alternative<m::CancelSignalled>(run(loop, service.cancel({id}))));
            auto disposition = accept && !expect_failure && !cancel_joined
                                   ? m::GenerationDisposition::accept
                                   : m::GenerationDisposition::discard;
            auto closed = run(loop, service.close({id, disposition}));
            check(std::holds_alternative<m::Joined>(closed));
            if (disposition == m::GenerationDisposition::accept)
                check(std::holds_alternative<m::Failure>(
                    run(loop, service.close({id, disposition}))));
            return std::move(std::get<m::Joined>(closed));
        }
        check(!std::holds_alternative<m::Failure>(next) &&
              !std::holds_alternative<m::Cancelled>(next));
    }
    check(false);
    return {};
}
ir::LeftStamp stamp(ir::Json const& value) {
    return {value.at("incarnation").get<std::string>(), value.at("cut").get<std::string>(),
            value.at("revision").get<std::uint64_t>(), value.at("generation").get<std::uint64_t>()};
}
int main(int argc, char** argv) {
    check(argc == 4 || argc == 5);
    auto option = argc == 5 ? std::string_view(argv[4]) : std::string_view{};
    if (argc == 5)
        check((option.starts_with("model=") && option.size() > 6) || option == "deepseek-replay" ||
              option == "instructions" || option == "marker-explicit" ||
              option == "marker-hybrid" || option == "marker-gateway-explicit" ||
              option == "marker-gateway-hybrid" || option == "anthropic-economic" ||
              option == "anthropic-economic-gateway" || option == "anthropic-economic-scoped" ||
              option == "anthropic-economic-keepalive" ||
              option == "anthropic-economic-keepalive-gateway");
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto steps = ir_test::take(ir::parse_json(input));
    check(steps.is_array());
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    ir::Json metrics = ir::Json::array();
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto storage = flux_foundry::make_lite_ptr<Storage>();
        storage->record = std::ranges::any_of(
            steps, [](auto const& step) { return step.value("capture_prefix", false); });
        auto http = flux_foundry::make_lite_ptr<HostHttp>(loop, storage);
        m::Registry registry;
        auto images = std::filesystem::path(argv[1]).parent_path();
        auto assembly = images / (option == "deepseek-replay" ? "pal_model_deepseek_assembly.so"
                                                              : "pal_model_default_assembly.so");
        auto strategy = images / "pal_model_common_strategies.so";
        auto config = m::EndpointConfig{
            "endpoint",        "offline", argv[3], {argv[2]}, {{"X-Arbitrary", "one"}},
            ir::Json::object()};
        if (option.starts_with("model="))
            config.model_id = std::string(option.substr(6));
        if (config.shape.value != "openai_completion")
            config.model_options = {{"count_input", true}};
        const bool exchange_probe = !steps.empty() && steps.front().value("exchange_probe", false);
        if (exchange_probe)
            config.model_options["cache_affinity"] = {{"kind", "key"}, {"profile", ""}};
        if (option == "instructions")
            config.model_options["instructions"] = true;
        if (option.starts_with("marker-")) {
            check(config.shape.value == "openai_response" ||
                  config.shape.value == "openai_completion");
            bool gateway = option.starts_with("marker-gateway-"),
                 hybrid = option.ends_with("-hybrid");
            config.model_options["cache_affinity"] = {{"kind", gateway ? "key_session" : "key"},
                                                      {"profile", ""}};
            config.model_options["cache_marker_policy"] = {{"mode", hybrid ? "hybrid" : "explicit"},
                                                           {"gateway", gateway},
                                                           {"lookup_limit", hybrid ? 2 : 4}};
            if (config.shape.value == "openai_completion")
                config.model_options["instructions"] = true;
        }
        bool economic = option.starts_with("anthropic-economic");
        if (economic) {
            check(config.shape.value == "anthropic_messages");
            bool gateway = option.ends_with("-gateway");
            config.model_options["instructions"] = true;
            if (option.ends_with("-scoped")) {
                config.model_id = "claude-opus-5-5";
                config.model_options["always_adaptive"] = true;
                config.model_options["turn_scoped_instructions"] = true;
                config.model_options["effort_updates"] = true;
            }
            config.model_options["anthropic_cache_policy"] = {
                {"gateway", gateway}, {"minimum", 1024},    {"threshold", 0},
                {"read", .1},         {"anchor_write", 2.}, {"frontier_write", 1.25}};
            if (gateway)
                config.model_options["cache_affinity"] = {{"kind", "session"}, {"profile", ""}};
            if (option.find("keepalive") != std::string_view::npos)
                config.model_options["anthropic_keepalive"] = true;
        }
        check(bool(registry.publish_composed(
            assembly, argv[1], strategy, config,
            {m::IoPort<m::HttpIo>(http), {}, m::IoPort<m::WireStorage>(storage)})));
        auto service = registry.bind("endpoint");
        // This uses the actual loaded shape, not a standalone serializer.
        // Native-producer strings are admitted by typed IR construction but
        // malformed wire text/schema must be refused before HTTP submission.
        if (auto* incompatible = std::getenv("PAL_NATIVE_INCOMPATIBLE_MODEL_IMAGE")) {
            check(registry
                      .publish(incompatible, config,
                               {m::IoPort<m::HttpIo>(http), {}, m::IoPort<m::WireStorage>(storage)})
                      .code == m::RegistryCode::abi_mismatch);
        }
        for (bool bad_schema : {false, true}) {
            ir::Message message;
            message.message_id = "malformed";
            message.role = ir::Role::user;
            message.parts.emplace_back(ir::Text{bad_schema ? "valid" : std::string("\xc0\x80", 2)});
            ir::Request request;
            request.messages = ir_test::take(ir::NativeValues::seal_messages({std::move(message)}));
            request.policy.max_output_tokens = 1;
            if (bad_schema)
                request.tools = ir_test::take(ir::NativeValues::seal_tools(
                    {{"tool",
                      "description",
                      {{"bad", std::numeric_limits<double>::quiet_NaN()}}}}));
            auto bound = ir_test::take(ir::NativeValues::seal_request(std::move(request)));
            auto result = run(loop, service.generate({bound, "malformed", false, 3000}));
            auto* failed = std::get_if<m::Failure>(&result);
            check(failed && failed->kind == m::FailureKind::invalid_request &&
                  failed->extent == m::Extent::not_submitted &&
                  failed->ir_error == ir::ErrorKind::schema);
            check(http->admissions == 0);
        }

        if (config.shape.value == "openai_completion") {
            ir::Message left, right;
            left.message_id = "blank-system";
            left.role = ir::Role::system;
            left.parts.emplace_back(ir::Text{" "});
            right.message_id = "malformed-merged-system";
            right.role = ir::Role::system;
            right.parts.emplace_back(ir::Text{std::string("\xc0\x80", 2)});
            ir::Request request;
            request.messages =
                ir_test::take(ir::NativeValues::seal_messages({std::move(left), std::move(right)}));
            request.policy.max_output_tokens = 1;
            auto bound = ir_test::take(ir::NativeValues::seal_request(std::move(request)));
            auto result = run(loop, service.generate({bound, "malformed-merged", false, 3000}));
            auto* failed = std::get_if<m::Failure>(&result);
            check(failed && failed->kind == m::FailureKind::invalid_request &&
                  failed->extent == m::Extent::not_submitted &&
                  failed->ir_error == ir::ErrorKind::schema);
            check(http->admissions == 0);
        }

        {
            ir::Message system;
            system.message_id = "malformed-left";
            system.role = ir::Role::system;
            system.prompt_region = ir::Region::stable_system;
            system.parts.emplace_back(ir::Text{std::string("\xed\xa0\x80", 3)});
            auto batch = ir_test::take(ir::NativeValues::seal_messages({std::move(system)}));
            auto bad_left = ir_test::take(ir::NativeValues::seal_left(
                {"bad-incarnation", "bad-cut", 1, 1}, std::move(batch)));
            ir::Message user;
            user.message_id = "right";
            user.role = ir::Role::user;
            user.parts.emplace_back(ir::Text{"valid"});
            ir::Request request;
            request.messages = ir_test::take(ir::NativeValues::seal_messages({std::move(user)}));
            request.left = std::move(bad_left);
            request.policy.max_output_tokens = 1;
            auto bound = ir_test::take(ir::NativeValues::seal_request(std::move(request)));
            auto result = run(loop, service.generate({bound, "malformed-left", false, 3000}));
            auto* failed = std::get_if<m::Failure>(&result);
            check(failed && failed->kind == m::FailureKind::invalid_request &&
                  failed->extent == m::Extent::not_submitted &&
                  failed->ir_error == ir::ErrorKind::schema);
            check(http->admissions == 0);
            http->reset();
        }
        ir::FrozenLeftRef left;
        ir::MessageBatch backing;
        std::vector<ir::MessageBatch> active_leaves;
        std::optional<ir::FrozenInput::Identity> previous_input;
        struct Pending {
            m::StreamId id;
            std::shared_ptr<std::optional<m::Observation>> first;
        };
        std::vector<Pending> pending;
        ir::WireDescriptionRef prior_description;
        std::optional<m::anthropic_cache::Ticket> last_candidate, offered;
        for (auto& step : steps) {
            http->reset();
            http->capture_prefix = step.value("capture_prefix", false);
            auto action = step.at("action").get<std::string>();
            if (action == "join_pending") {
                check(pending.size() == 1 && economic);
                auto item = std::move(pending.front());
                pending.clear();
                while (!*item.first)
                    uv_run(&loop, UV_RUN_ONCE);
                check(std::holds_alternative<m::Activity>(**item.first));
                auto joined = join(loop, service, item.id, false, true);
                check(joined.anthropic &&
                      joined.anthropic->kind == m::anthropic_cache::SettlementKind::credited);
                auto row = http->metrics();
                row["keepalive_offered"] = joined.anthropic->keepalive_available;
                metrics.push_back(std::move(row));
                continue;
            }
            if (action == "retire_cache_turn") {
                auto retired =
                    run(loop, service.retire_cache_turn({step.at("turn").get<std::string>()}));
                auto row = http->metrics();
                row["retired"] = std::get<m::CacheTurnRetired>(retired).scopes;
                metrics.push_back(std::move(row));
                continue;
            }
            if (action == "keepalive" || action == "keepalive_refused" ||
                action == "keepalive_drop_prepared") {
                auto const& ticket = step.value("candidate", false) ? last_candidate : offered;
                check(bool(ticket));
                auto opened = run(loop, service.prepare_keepalive({*ticket, 3000}));
                if (action == "keepalive_refused") {
                    auto* error = std::get_if<m::Failure>(&opened);
                    check(error && error->kind == m::FailureKind::closed &&
                          error->extent == m::Extent::not_submitted);
                    metrics.push_back(http->metrics());
                    continue;
                }
                auto* stream = std::get_if<m::StreamOpened>(&opened);
                check(stream && !stream->evidence.anthropic);
                if (action == "keepalive_drop_prepared") {
                    check(std::holds_alternative<m::Joined>(
                        run(loop, service.drop_keepalive({*ticket}))));
                    auto next = run(loop, service.next({stream->id}));
                    auto* error = std::get_if<m::Failure>(&next);
                    check(error && error->kind == m::FailureKind::closed &&
                          error->extent == m::Extent::not_submitted);
                    check(
                        std::holds_alternative<m::Joined>(run(loop, service.close({stream->id}))));
                    metrics.push_back(http->metrics());
                    continue;
                }
                bool ended = false;
                ir::Json usage;
                for (unsigned i = 0; i < 1000; ++i) {
                    auto current = run(loop, service.next({stream->id}));
                    if (auto* done = std::get_if<m::KeepaliveCompleted>(&current)) {
                        check(bool(done->evidence.usage));
                        usage = ir::encode_usage_facts(&*done->evidence.usage);
                        ended = true;
                        break;
                    }
                    if (auto* error = std::get_if<m::Failure>(&current)) {
                        check(step.value("fail_join", false));
                        usage = ir::Json{{"failure", static_cast<unsigned>(error->kind)}};
                        ended = true;
                        break;
                    }
                    check(std::holds_alternative<m::Activity>(current));
                }
                check(ended);
                auto closed = run(loop, service.close({stream->id}));
                check(std::holds_alternative<m::Joined>(closed) &&
                      !std::get<m::Joined>(closed).anthropic);
                auto row = http->metrics();
                row["keepalive_usage"] = std::move(usage);
                metrics.push_back(std::move(row));
                continue;
            }
            if (previous_input)
                check(previous_input->expired());
            auto source = left;
            if (action == "seal" || action == "extend" || action == "invalid_extend" ||
                action == "invalid_seal" || action == "bad_projection" ||
                action == "storage_refused") {
                auto batch = ir_test::take(ir::decode_messages(std::move(step.at("segment"))));
                bool invalid = action == "invalid_extend" || action == "invalid_seal";
                auto sealed = ir::NativeValues::seal_left(
                    stamp(step.at("stamp")), std::move(batch),
                    action == "extend" || action == "invalid_extend" ? left : ir::FrozenLeftRef{});
                if (auto* error = std::get_if<ir::Error>(&sealed)) {
                    check(invalid && error->kind == ir::ErrorKind::schema &&
                          !error->diagnostic.empty());
                    metrics.push_back(http->metrics());
                    continue;
                }
                check(!invalid);
                source = std::get<0>(std::move(sealed));
                if (action == "storage_refused")
                    storage->refuse_after = 1;
                else if (action != "bad_projection")
                    left = source;
            } else if (action == "full" || action == "detached")
                source = {};
            else if (action == "reload") {
                check(pending.empty());
                check(bool(registry.publish_composed(
                    assembly, argv[1], strategy, config,
                    {m::IoPort<m::HttpIo>(http), {}, m::IoPort<m::WireStorage>(storage)})));
                service = registry.bind("endpoint");
                check(registry.collect_retired().value == 1);
            } else if (action == "no_storage") {
                check(pending.empty());
                check(bool(registry.publish_composed(assembly, argv[1], strategy, config,
                                                     {m::IoPort<m::HttpIo>(http)})));
                service = registry.bind("endpoint");
                check(registry.collect_retired().value == 1);
            } else
                check(action == "reuse" || action == "count_refused" || action == "count");
            auto ref = ir_test::take(ir::decode_request(std::move(step.at("request"))));
            auto request = *ref.get();
            if (exchange_probe)
                request.logical_scope_id = "pal:resident";
            if (step.contains("destination")) {
                auto target = config;
                target.endpoint_id = "target";
                target.model_id = "other";
                if (step.at("destination") != "unbound")
                    target.model_options["replay_bindings"] = ir::Json::array({ir::Json::array(
                        {config.shape.value, config.endpoint_id, config.model_id})});
                if (step.at("destination") == "changed" && storage->latest)
                    storage->latest->contract = "input-v2";
                check(bool(registry.publish_composed(
                    assembly, argv[1], strategy, target,
                    {m::IoPort<m::HttpIo>(http), {}, m::IoPort<m::WireStorage>(storage)})));
                service = registry.bind("target");
            }
            request.left = source;
            if (action == "detached") {
                if (step.contains("segment")) {
                    auto previous = backing.identity();
                    backing = ir_test::take(ir::decode_messages(std::move(step.at("segment"))));
                    check(previous.expired());
                }
                std::vector<ir::MessageSlice> slices;
                for (auto const& range : step.at("ranges"))
                    slices.push_back(ir_test::take(ir::MessageSlice::select(
                        backing, range.at(0).get<std::size_t>(), range.at(1).get<std::size_t>())));
                request.frozen_input =
                    ir_test::take(ir::NativeValues::seal_input(std::move(slices)));
                if (step.value("model_metadata", false))
                    request.frozen_input =
                        ir_test::take(ir::NativeValues::model_input(request.frozen_input));
                previous_input = request.frozen_input.identity();
            }
            if (auto additions = step.find("active_leaves"); additions != step.end())
                for (auto& leaf : *additions)
                    active_leaves.push_back(ir_test::take(ir::decode_messages(std::move(leaf))));
            if (auto selected = step.find("active_order"); selected != step.end()) {
                std::vector<ir::MessageSlice> slices;
                for (auto const& index : *selected) {
                    auto const& leaf = active_leaves[index.get<std::size_t>()];
                    slices.push_back(
                        ir_test::take(ir::MessageSlice::select(leaf, 0, leaf->size())));
                }
                request.active_input =
                    ir_test::take(ir::NativeValues::seal_active_input(std::move(slices)));
            }
            auto bound = ir_test::take(ir::NativeValues::seal_request(std::move(request)));
            std::uint64_t prepare_wall_ns = 0, prepare_cpu_ns = 0;
            ir::Json markers = nullptr, description = nullptr, anthropic = nullptr;
            bool offered_this = false;
            if (action == "count_refused") {
                auto counted = run(loop, service.count({bound, 3000}));
                check(std::get<m::Failure>(counted).kind == m::FailureKind::unsupported);
            } else if (action == "count") {
                auto counted =
                    run(loop, service.count({bound, 3000, m::CountMode::generation, true}));
                check(std::get<m::Counted>(counted).input_tokens == 41);
            } else {
                auto wall_start = std::chrono::steady_clock::now();
                auto cpu_start = std::clock();
                std::optional<m::GenerationCacheScope> scope;
                if (economic)
                    scope.emplace(
                        m::GenerationCacheScope{step.value("cache_turn", std::string{}),
                                                step.value("frontier_turn", std::string{}),
                                                step.value("capture_keepalive", false)});
                auto generated = run(loop, service.generate({bound,
                                                             "projection",
                                                             step.value("streaming", false),
                                                             3000,
                                                             {},
                                                             std::move(scope)}));
                prepare_wall_ns =
                    static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                   std::chrono::steady_clock::now() - wall_start)
                                                   .count());
                auto cpu_end = std::clock();
                if (cpu_start != std::clock_t(-1) && cpu_end >= cpu_start)
                    prepare_cpu_ns = static_cast<std::uint64_t>(double(cpu_end - cpu_start) * 1e9 /
                                                                CLOCKS_PER_SEC);
                if (action == "bad_projection" || action == "no_storage" ||
                    action == "storage_refused" || step.value("expect_unsupported", false) ||
                    step.value("expect_replay_refusal", false)) {
                    auto* failure = std::get_if<m::Failure>(&generated);
                    check(failure && failure->extent == m::Extent::not_submitted);
                    if (action == "storage_refused")
                        check(failure->kind == m::FailureKind::unavailable &&
                              !failure->diagnostic.empty());
                    else if (step.value("expect_replay_refusal", false))
                        check((failure->kind == m::FailureKind::unsupported ||
                               failure->kind == m::FailureKind::invalid_request) &&
                              failure->diagnostic.find("private recovery replay") !=
                                  std::string::npos);
                    else
                        check(failure->kind == m::FailureKind::unsupported);
                } else {
                    auto* opened = std::get_if<m::StreamOpened>(&generated);
                    if (!opened) {
                        auto const& error = std::get<m::Failure>(generated);
                        std::cerr << "generation refused: " << error.diagnostic << "\n";
                    }
                    check(opened);
                    if (auto const& e = opened->evidence.anthropic) {
                        last_candidate = e->plan.ticket;
                        if (step.value("probe_keepalive_before_accept", false)) {
                            auto refused =
                                run(loop, service.prepare_keepalive({*last_candidate, 3000}));
                            check(std::get<m::Failure>(refused).kind == m::FailureKind::closed);
                        }
                        auto plan = anthropic_test::plan_json(e->plan);
                        ir::Json facts = ir::Json::array();
                        for (auto const& point : e->plan.points) {
                            auto const& span = point.span;
                            ir::Json path = nullptr;
                            if (span.target) {
                                path = ir::Json::array(
                                    {span.target->root == m::anthropic_cache::Root::system
                                         ? "system"
                                         : "messages",
                                     span.target->item});
                                if (span.target->block) {
                                    path.push_back("content");
                                    path.push_back(*span.target->block);
                                }
                            }
                            constexpr std::string_view parents[] = {"unknown", "text", "user",
                                                                    "assistant", "system"};
                            facts.push_back(
                                {{"id", span.message_id},
                                 {"fingerprint", span.fingerprint},
                                 {"path", std::move(path)},
                                 {"tokens", span.tokens},
                                 {"parent", parents[static_cast<unsigned>(span.parent)]}});
                        }
                        anthropic = {
                            {"plan", std::move(plan)},
                            {"facts", std::move(facts)},
                            {"context", e->estimated_context_tokens},
                            {"applied", std::vector<std::string>(
                                            e->applied.begin(),
                                            e->applied.begin() +
                                                static_cast<std::ptrdiff_t>(e->applied_count))},
                            {"lookups", e->lookup_probes}};
                    }
                    if (auto const& e = opened->evidence.markers) {
                        ir::Json points = ir::Json::array();
                        for (auto const& p : e->points)
                            points.push_back({{"label", static_cast<unsigned>(p.label)},
                                              {"root", static_cast<unsigned>(p.root)},
                                              {"lane", static_cast<unsigned>(p.lane)},
                                              {"item", p.item},
                                              {"block", p.block},
                                              {"position", p.message_position},
                                              {"closed", p.closed_anchor},
                                              {"id", p.message_id},
                                              {"fingerprint", p.fingerprint},
                                              {"tokens", p.prefix_tokens},
                                              {"parent", p.parent_item_type},
                                              {"continuity", p.continuity_only}});
                        markers = {{"points", std::move(points)},
                                   {"prefix", e->estimated_prefix_tokens},
                                   {"context", e->estimated_context_tokens},
                                   {"key", e->cache_key}};
                    }
                    if (opened->evidence.wire_description) {
                        description = describe(opened->evidence.wire_description);
                        auto comparison = ir::compare_wire_descriptions(
                            prior_description, opened->evidence.wire_description);
                        description["shared"] = comparison.shared_units_skipped;
                        description["compared"] = comparison.compared_units;
                        constexpr std::string_view reasons[] = {
                            "first_request",  "tools_changed",   "parameters_changed",
                            "prefix_changed", "dynamic_changed", "history_appended",
                            "unchanged"};
                        constexpr std::string_view components[] = {"stable", "history", "dynamic",
                                                                   "unknown", "tools"};
                        description["comparison"] = {
                            {"change_reason", reasons[static_cast<unsigned>(comparison.reason)]},
                            {"prefix_preserved", comparison.prefix_preserved},
                            {"first_different_item",
                             comparison.first_different_item
                                 ? ir::Json(*comparison.first_different_item)
                                 : ir::Json(nullptr)},
                            {"first_different_component",
                             comparison.first_different_component
                                 ? ir::Json(components[static_cast<unsigned>(
                                       *comparison.first_different_component)])
                                 : ir::Json(nullptr)},
                            {"dynamic_unchanged", comparison.dynamic_unchanged
                                                      ? ir::Json(*comparison.dynamic_unchanged)
                                                      : ir::Json(nullptr)}};

                        if (!comparison.dynamic_unchanged)
                            description["comparison"].erase("dynamic_unchanged");
                        prior_description = opened->evidence.wire_description;
                    }
                    if (step.value("early_accept_refused", false)) {
                        auto refused = run(
                            loop, service.close({opened->id, m::GenerationDisposition::accept}));
                        check(std::get<m::Failure>(refused).kind ==
                              m::FailureKind::invalid_request);
                    }
                    if (step.value("discard_prepared", false)) {
                        check(std::holds_alternative<m::Joined>(
                            run(loop, service.close({opened->id}))));
                    } else if (step.value("defer", false)) {
                        // Generate now owns a staged request, not a submitted exchange.
                        // Start the first pull (the submission authority) and keep its
                        // owning completion across the next projection replacement.
                        auto first = std::make_shared<std::optional<m::Observation>>();
                        portal::ff::start_invocation(
                            service.next({opened->id}),
                            [first](flux_foundry::result_t<m::Observation, portal::async_error>
                                        result) noexcept {
                                check(result.has_value());
                                first->emplace(std::move(result).value());
                            });
                        pending.push_back({opened->id, std::move(first)});
                    } else {
                        auto joined =
                            join(loop, service, opened->id, step.value("fail_join", false),
                                 economic && !step.value("reject_response", false),
                                 step.value("cancel_joined", false), option == "deepseek-replay");
                        if (joined.anthropic && joined.anthropic->keepalive_available) {
                            offered = joined.anthropic->ticket;
                            offered_this = true;
                        }
                    }
                }
            }
            auto row = http->metrics();
            if (http->capture_prefix)
                row["prefix_chunks"] = std::move(http->prefix_chunks);
            row["prepare_wall_ns"] = prepare_wall_ns;
            row["prepare_cpu_ns"] = prepare_cpu_ns;
            if (step.value("capture_keepalive", false))
                row["keepalive_offered"] = offered_this;
            if (!anthropic.is_null())
                row["anthropic"] = std::move(anthropic);
            if (!markers.is_null())
                row["markers"] = std::move(markers);
            if (!description.is_null())
                row["description"] = std::move(description);
            metrics.push_back(std::move(row));
        }
        for (auto const& item : pending) {
            while (!*item.first)
                uv_run(&loop, UV_RUN_ONCE);
            check(std::holds_alternative<m::Activity>(**item.first));
            join(loop, service, item.id, false, economic);
        }
        if (exchange_probe) {
            check(bool(registry.retire("target")));
            service = {};
            check(registry.collect_retired().value == 1);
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
    std::cout << metrics.dump() << '\n';
}
