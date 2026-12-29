#include <pal_native/transfer.hpp>
#include <utility>
#include <lease/lease.hpp>
#include <pal_native/json_write.hpp>
#include "../../../src/model/closed_input.hpp"
#include "pal_native/model_registry.hpp"
#include "pal_native/wire_diagnostics.hpp"
#include "ir_test_support.hpp"
#include "anthropic_cache_test_support.hpp"
#include "model_invocation_fixture.hpp"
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
using model_fixture::run;
void check(bool b, std::source_location loc) {
    if (!b) {
        std::cerr << "check failed " << loc.line() << "\n";
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

std::string diagnostic_hex(ir::WireHash value) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(value.size() * 2);
    for (auto byte : value) {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}
ir::Json describe(ir::WireDescriptionRef value) {
    auto exported = value->read([](ir::WireDescriptionData data) {
        ir::WireDescriptionExport result{
            {data.components, data.parameters, data.count, data.non_dynamic}, {}};
        result.units.reserve(data.count);
        for (auto slice : data.slices)
            for (auto i = slice.begin; i < slice.end; ++i)
                result.units.push_back(slice.at(i));
        return result;
    });
    constexpr std::string_view names[] = {"stable", "history", "dynamic", "unknown", "tools"};
    ir::Json units = ir::Json::array(), components = ir::Json::object();
    for (auto unit : exported.units)
        units.push_back(ir::Json::array({names[static_cast<unsigned>(unit.region)],
                                         diagnostic_hex(unit.digest.hash), unit.digest.bytes}));
    for (std::size_t i = 0; i < exported.summary.components.size(); ++i) {
        auto d = exported.summary.components[i];
        wire_json::put(&components, std::string(names[i]),
                       {{"hash", diagnostic_hex(d.hash)}, {"bytes", d.bytes}});
    }
    return {{"_items", transfer::move(units)},
            {"components", transfer::move(components)},
            {"parameters_hash", diagnostic_hex(exported.summary.parameters)}};
}
struct Storage final : m::ExchangeStorage {
    std::vector<std::pair<http::UploadChunk, std::vector<std::size_t>>> runs;
    bool record = false;
    void closed_run(http::UploadChunk pin, std::vector<std::size_t> ends) {
        if (record)
            runs.emplace_back(transfer::move(pin), transfer::move(ends));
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
    http::UploadChunk seal(std::string bytes) {
        if (refuse_after && new_chunks.size() >= *refuse_after)
            return {};
        sealed += bytes.size();
        auto chunk = http::Pool::seal_upload_chunk(transfer::move(bytes));
        new_chunks.push_back(chunk);
        return chunk;
    }
};
struct HostHttp final {
    std::unique_ptr<http::Pool> pool;
    flux_foundry::lite_ptr<Storage> storage;
    std::size_t submitted = 0, reused = 0, chunks = 0, admissions = 0;
    bool chunked = false, capture_prefix = false;
    ir::Json prefix_chunks = ir::Json::array();
    explicit HostHttp(uv_loop_t* loop, flux_foundry::lite_ptr<Storage> s)
        : pool(model_fixture::make_pool(loop, 8)), storage(transfer::move(s)) {}
    void reset() {
        submitted = reused = chunks = admissions = 0;
        chunked = false;
        capture_prefix = false;
        wire_json::replace(&prefix_chunks, ir::Json::array());
        storage->reset();
    }
    http::Admission submit(http::Request r) noexcept {
        ++admissions;
        chunked = bool(r.chunk_body);
        if (chunked) {
            CHECK(!r.body);
            chunks = r.chunk_body->chunks.size();
            for (auto chunk : r.chunk_body->chunks) {
                CHECK(bool(chunk));
                submitted += chunk.bytes().size();
                if (std::none_of(storage->new_chunks.begin(), storage->new_chunks.end(),
                                 [chunk](auto created) { return chunk.shares_backing(created); })) {
                    reused += chunk.bytes().size();
                    if (capture_prefix) {
                        for (auto run = storage->runs.begin(); run != storage->runs.end(); ++run)
                            if (chunk.shares_backing(run->first))
                                prefix_chunks.push_back(
                                    {{"wire", std::string(chunk.bytes())}, {"ends", run->second}});
                    }
                }
            }
        } else if (r.body)
            submitted = r.body->size();
        return pool->submit(transfer::move(r));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept {
        return pool->next(id, transfer::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept {
        return pool->cancel(id);
    }
    ir::Json metrics() const {
        return {{"sealed", storage->sealed}, {"submitted", submitted}, {"reused", reused},
                {"chunks", chunks},          {"chunked", chunked},     {"admissions", admissions}};
    }
};
struct JoinExpectation {
    bool expect_failure{};
    bool accept{};
    bool cancel_joined{};
    bool expect_private_replay{};
};
m::Joined join(uv_loop_t* loop, m::BoundService service, m::StreamId id, JoinExpectation expected) {
    for (unsigned i = 0; i < 1000; ++i) {
        auto next = run(loop, service.next({id}));
        if (std::holds_alternative<m::Completed>(next) ||
            std::holds_alternative<m::Failure>(next)) {
            CHECK(std::holds_alternative<m::Failure>(next) == expected.expect_failure);
            if (expected.expect_private_replay) {
                auto* completed = std::get_if<m::Completed>(&next);
                CHECK(completed && completed->response &&
                      completed->response->finish_reason == ir::Finish::length);

                CHECK(completed->response->message.controls.recovery_replay ==
                          ir::RecoveryReplay::preserve &&
                      completed->response->message.replay);
                CHECK(!completed->response->message.metadata.contains(
                    "preserve_replay_for_output_recovery"));
                CHECK((ir::MessageView(
                           lease::access::make_ro(std::as_const(completed->response->message)),
                           ir::MetadataSelection::model)
                           .metadata.size() == 0));
                CHECK(ir_test::take(ir::encode_message(
                          &completed->response->message))["metadata"]
                                                         ["preserve_replay_for_output_recovery"] ==
                      true);
            }
            if (expected.cancel_joined)
                CHECK(
                    (std::holds_alternative<m::CancelSignalled>(run(loop, service.cancel({id})))));
            auto disposition =
                expected.accept && !expected.expect_failure && !expected.cancel_joined
                    ? m::GenerationDisposition::accept
                    : m::GenerationDisposition::discard;
            auto closed = run(loop, service.close({id, disposition}));
            CHECK(std::holds_alternative<m::Joined>(closed));
            if (disposition == m::GenerationDisposition::accept)
                CHECK((std::holds_alternative<m::Failure>(
                    run(loop, service.close({id, disposition})))));
            return std::get<m::Joined>(transfer::move(closed));
        }
        CHECK(!std::holds_alternative<m::Failure>(next) &&
              !std::holds_alternative<m::Cancelled>(next));
    }
    CHECK(false);
    return {};
}
ir::LeftStamp stamp(ir::Json value) {
    return {value.at("incarnation").get<std::string>(), value.at("cut").get<std::string>(),
            value.at("revision").get<std::uint64_t>(), value.at("generation").get<std::uint64_t>()};
}
int main(int argc, char** argv) {
    CHECK(argc == 4 || argc == 5);
    auto option = argc == 5 ? std::string_view(argv[4]) : std::string_view{};
    if (argc == 5)
        CHECK((option.starts_with("model=") && option.size() > 6) || option == "deepseek-replay" ||
              option == "instructions" || option == "marker-explicit" ||
              option == "marker-hybrid" || option == "marker-gateway-explicit" ||
              option == "marker-gateway-hybrid" || option == "anthropic-economic" ||
              option == "anthropic-economic-gateway" || option == "anthropic-economic-scoped" ||
              option == "anthropic-economic-keepalive" ||
              option == "anthropic-economic-keepalive-gateway");
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto steps = ir_test::take(ir::parse_json(input));
    CHECK(steps.is_array());
    uv_loop_t loop{};
    CHECK(uv_loop_init(&loop) == 0);
    ir::Json metrics = ir::Json::array();
    {
        flux_foundry::uv_executor ff(&loop, 64);
        auto storage = flux_foundry::make_lite_ptr<Storage>();
        for (auto it = steps.begin(); it != steps.end(); ++it)
            if (it->value("capture_prefix", false)) {
                storage->record = true;
                break;
            }
        auto http = flux_foundry::make_lite_ptr<HostHttp>(&loop, storage);
        m::Registry registry;
        auto images = std::filesystem::path(argv[1]).parent_path();
        auto assembly = images / (option == "deepseek-replay" ? "pal_model_deepseek_assembly.so"
                                                              : "pal_model_default_assembly.so");
        auto strategy = images / "pal_model_common_strategies.so";
        auto config = m::EndpointConfig{
            "endpoint",        "offline", argv[3], {argv[2]}, {{"X-Arbitrary", "one"}},
            ir::Json::object()};
        if (option.starts_with("model="))
            config.model_id.assign(std::string(option.substr(6)));
        if (config.shape.value != "openai_completion")
            wire_json::replace(&config.model_options, {{"count_input", true}});
        const bool exchange_probe = !steps.empty() && steps.front().value("exchange_probe", false);
        if (exchange_probe)
            wire_json::put(&config.model_options, "cache_affinity",
                           {{"kind", "key"}, {"profile", ""}});
        if (option == "instructions")
            wire_json::put(&config.model_options, "instructions", true);
        if (option.starts_with("marker-")) {
            CHECK(config.shape.value == "openai_response" ||
                  config.shape.value == "openai_completion");
            bool gateway = option.starts_with("marker-gateway-"),
                 hybrid = option.ends_with("-hybrid");
            wire_json::put(&config.model_options, "cache_affinity",
                           {{"kind", gateway ? "key_session" : "key"}, {"profile", ""}});
            wire_json::put(&config.model_options, "cache_marker_policy",
                           {{"mode", hybrid ? "hybrid" : "explicit"},
                            {"gateway", gateway},
                            {"lookup_limit", hybrid ? 2 : 4}});
            if (config.shape.value == "openai_completion")
                wire_json::put(&config.model_options, "instructions", true);
        }
        bool economic = option.starts_with("anthropic-economic");
        if (economic) {
            CHECK(config.shape.value == "anthropic_messages");
            bool gateway = option.ends_with("-gateway");
            wire_json::put(&config.model_options, "instructions", true);
            if (option.ends_with("-scoped")) {
                config.model_id.assign("claude-opus-5-5");
                wire_json::put(&config.model_options, "always_adaptive", true);
                wire_json::put(&config.model_options, "turn_scoped_instructions", true);
                wire_json::put(&config.model_options, "effort_updates", true);
            }
            wire_json::put(&config.model_options, "anthropic_cache_policy",
                           {{"gateway", gateway},
                            {"minimum", 1024},
                            {"threshold", 0},
                            {"read", .1},
                            {"anchor_write", 2.},
                            {"frontier_write", 1.25}});
            if (gateway)
                wire_json::put(&config.model_options, "cache_affinity",
                               {{"kind", "session"}, {"profile", ""}});
            if (option.find("keepalive") != std::string_view::npos)
                wire_json::put(&config.model_options, "anthropic_keepalive", true);
        }
        CHECK((bool(registry.publish_composed(
            assembly, argv[1], strategy, config,
            {m::IoPort<m::HttpIo>(http), {}, m::IoPort<m::WireStorage>(storage)}))));
        auto service = registry.bind("endpoint");
        // This uses the actual loaded shape, not a standalone serializer.
        // Native-producer strings are admitted by typed IR construction but
        // malformed wire text/schema must be refused before HTTP submission.
        if (auto* incompatible = std::getenv("PAL_NATIVE_INCOMPATIBLE_MODEL_IMAGE")) {
            CHECK(
                (registry
                     .publish(incompatible, config,
                              {m::IoPort<m::HttpIo>(http), {}, m::IoPort<m::WireStorage>(storage)})
                     .code == m::RegistryCode::abi_mismatch));
        }
        for (bool bad_schema : {false, true}) {
            ir::Message message;
            message.message_id.assign("malformed");
            message.role = ir::Role::user;
            message.parts.emplace_back(ir::Text{bad_schema ? "valid" : std::string("\xc0\x80", 2)});
            ir::Request request;
            lease::access::make_rw(request.messages)
                .assign(ir_test::take(ir::NativeValues::seal_messages({transfer::move(message)})));
            request.policy.max_output_tokens = 1;
            if (bad_schema)
                lease::access::make_rw(request.tools)
                    .assign(ir_test::take(ir::NativeValues::seal_tools(
                        {{"tool",
                          "description",
                          {{"bad", std::numeric_limits<double>::quiet_NaN()}}}})));
            auto bound = ir_test::take(ir::NativeValues::seal_request(transfer::move(request)));
            auto result = run(&loop, service.generate({bound, "malformed", false, 3000}));
            auto* failed = std::get_if<m::Failure>(&result);
            CHECK(failed && failed->kind == m::FailureKind::invalid_request &&
                  failed->extent == m::Extent::not_submitted &&
                  failed->ir_error == ir::ErrorKind::schema);
            CHECK(http->admissions == 0);
        }

        if (config.shape.value == "openai_completion") {
            ir::Message left, right;
            left.message_id.assign("blank-system");
            left.role = ir::Role::system;
            left.parts.emplace_back(ir::Text{" "});
            right.message_id.assign("malformed-merged-system");
            right.role = ir::Role::system;
            right.parts.emplace_back(ir::Text{std::string("\xc0\x80", 2)});
            ir::Request request;
            lease::access::make_rw(request.messages)
                .assign(ir_test::take(ir::NativeValues::seal_messages(
                    {transfer::move(left), transfer::move(right)})));
            request.policy.max_output_tokens = 1;
            auto bound = ir_test::take(ir::NativeValues::seal_request(transfer::move(request)));
            auto result = run(&loop, service.generate({bound, "malformed-merged", false, 3000}));
            auto* failed = std::get_if<m::Failure>(&result);
            CHECK(failed && failed->kind == m::FailureKind::invalid_request &&
                  failed->extent == m::Extent::not_submitted &&
                  failed->ir_error == ir::ErrorKind::schema);
            CHECK(http->admissions == 0);
        }

        {
            ir::Message system;
            system.message_id.assign("malformed-left");
            system.role = ir::Role::system;
            system.prompt_region = ir::Region::stable_system;
            system.parts.emplace_back(ir::Text{std::string("\xed\xa0\x80", 3)});
            auto batch = ir_test::take(ir::NativeValues::seal_messages({transfer::move(system)}));
            auto bad_left = ir_test::take(ir::NativeValues::seal_left(
                {"bad-incarnation", "bad-cut", 1, 1}, transfer::move(batch)));
            ir::Message user;
            user.message_id.assign("right");
            user.role = ir::Role::user;
            user.parts.emplace_back(ir::Text{"valid"});
            ir::Request request;
            lease::access::make_rw(request.messages)
                .assign(ir_test::take(ir::NativeValues::seal_messages({transfer::move(user)})));
            lease::access::make_rw(request.left).assign(transfer::move(bad_left));
            request.policy.max_output_tokens = 1;
            auto bound = ir_test::take(ir::NativeValues::seal_request(transfer::move(request)));
            auto result = run(&loop, service.generate({bound, "malformed-left", false, 3000}));
            auto* failed = std::get_if<m::Failure>(&result);
            CHECK(failed && failed->kind == m::FailureKind::invalid_request &&
                  failed->extent == m::Extent::not_submitted &&
                  failed->ir_error == ir::ErrorKind::schema);
            CHECK(http->admissions == 0);
            http->reset();
        }
        ir::FrozenLeftRef left;
        ir::MessageBatch backing;
        std::vector<ir::MessageBatch> active_leaves;
        std::optional<ir::FrozenInput::Identity> previous_input;
        struct Pending {
            m::StreamId id;
            std::unique_ptr<model_fixture::Pending<m::Observation>> first;
            void check_activity(uv_loop_t* owner) const {
                auto event = first->wait(owner);
                CHECK(event.has_value() && std::holds_alternative<m::Activity>(event.value()));
            }
        };
        std::vector<Pending> pending;
        ir::WireDescriptionRef prior_description;
        std::optional<m::anthropic_cache::Ticket> last_candidate, offered;
        for (auto member = steps.begin(); member != steps.end(); ++member) {
            auto step = std::exchange(*member, ir::Json{});
            http->reset();
            http->capture_prefix = step.value("capture_prefix", false);
            auto action = step.at("action").get<std::string>();
            if (action == "join_pending") {
                CHECK(pending.size() == 1 && economic);
                auto item = std::exchange(pending.front(), {});
                pending.clear();
                item.check_activity(&loop);
                auto joined = join(&loop, service, item.id, {.accept = true});
                CHECK(joined.anthropic &&
                      joined.anthropic->kind == m::anthropic_cache::SettlementKind::credited);
                auto row = http->metrics();
                wire_json::put(&row, "keepalive_offered", joined.anthropic->keepalive_available);
                metrics.push_back(transfer::move(row));
                continue;
            }
            if (action == "retire_cache_turn") {
                auto retired =
                    run(&loop, service.retire_cache_turn({step.at("turn").get<std::string>()}));
                auto row = http->metrics();
                wire_json::put(&row, "retired", std::get<m::CacheTurnRetired>(retired).scopes);
                metrics.push_back(transfer::move(row));
                continue;
            }
            if (action == "keepalive" || action == "keepalive_refused" ||
                action == "keepalive_drop_prepared") {
                auto ticket = step.value("candidate", false) ? last_candidate : offered;
                CHECK(bool(ticket));
                auto opened = run(&loop, service.prepare_keepalive({*ticket, 3000}));
                if (action == "keepalive_refused") {
                    auto* error = std::get_if<m::Failure>(&opened);
                    CHECK(error && error->kind == m::FailureKind::closed &&
                          error->extent == m::Extent::not_submitted);
                    metrics.push_back(http->metrics());
                    continue;
                }
                auto* stream = std::get_if<m::StreamOpened>(&opened);
                CHECK(stream && !stream->evidence.anthropic);
                if (action == "keepalive_drop_prepared") {
                    CHECK((std::holds_alternative<m::Joined>(
                        run(&loop, service.drop_keepalive({*ticket})))));
                    auto next = run(&loop, service.next({stream->id}));
                    auto* error = std::get_if<m::Failure>(&next);
                    CHECK(error && error->kind == m::FailureKind::closed &&
                          error->extent == m::Extent::not_submitted);
                    CHECK((std::holds_alternative<m::Joined>(
                        run(&loop, service.close({stream->id})))));
                    metrics.push_back(http->metrics());
                    continue;
                }
                bool ended = false;
                ir::Json usage;
                for (unsigned i = 0; i < 1000; ++i) {
                    auto current = run(&loop, service.next({stream->id}));
                    if (auto* done = std::get_if<m::KeepaliveCompleted>(&current)) {
                        CHECK(bool(done->evidence.usage));
                        wire_json::replace(&usage, ir::encode_usage_facts(&*done->evidence.usage));
                        ended = true;
                        break;
                    }
                    if (auto* error = std::get_if<m::Failure>(&current)) {
                        CHECK((step.value("fail_join", false)));
                        wire_json::replace(
                            &usage, ir::Json{{"failure", static_cast<unsigned>(error->kind)}});
                        ended = true;
                        break;
                    }
                    CHECK(std::holds_alternative<m::Activity>(current));
                }
                CHECK(ended);
                auto closed = run(&loop, service.close({stream->id}));
                CHECK(std::holds_alternative<m::Joined>(closed) &&
                      !std::get<m::Joined>(closed).anthropic);
                auto row = http->metrics();
                wire_json::put(&row, "keepalive_usage", transfer::move(usage));
                metrics.push_back(transfer::move(row));
                continue;
            }
            if (previous_input)
                CHECK(previous_input->expired());
            auto source = left;
            if (action == "seal" || action == "extend" || action == "invalid_extend" ||
                action == "invalid_seal" || action == "bad_projection" ||
                action == "storage_refused") {
                auto batch =
                    ir_test::take(ir::decode_messages(std::exchange(step.at("segment"), {})));
                bool invalid = action == "invalid_extend" || action == "invalid_seal";
                auto sealed = ir::NativeValues::seal_left(
                    stamp(step.at("stamp")), transfer::move(batch),
                    action == "extend" || action == "invalid_extend" ? left : ir::FrozenLeftRef{});
                if (auto* error = std::get_if<ir::Error>(&sealed)) {
                    CHECK(invalid && error->kind == ir::ErrorKind::schema &&
                          !error->diagnostic.empty());
                    metrics.push_back(http->metrics());
                    continue;
                }
                CHECK(!invalid);
                lease::access::make_rw(source).assign(std::get<0>(transfer::move(sealed)));
                if (action == "storage_refused")
                    storage->refuse_after.emplace(1);
                else if (action != "bad_projection")
                    lease::access::make_rw(left).assign(source);
            } else if (action == "full" || action == "detached")
                lease::access::make_rw(source).assign(ir::FrozenLeftRef{});
            else if (action == "reload") {
                CHECK(pending.empty());
                CHECK((bool(registry.publish_composed(
                    assembly, argv[1], strategy, config,
                    {m::IoPort<m::HttpIo>(http), {}, m::IoPort<m::WireStorage>(storage)}))));
                lease::access::make_rw(service).assign(registry.bind("endpoint"));
                CHECK(registry.collect_retired().value == 1);
            } else if (action == "no_storage") {
                CHECK(pending.empty());
                CHECK((bool(registry.publish_composed(assembly, argv[1], strategy, config,
                                                      {m::IoPort<m::HttpIo>(http)}))));
                lease::access::make_rw(service).assign(registry.bind("endpoint"));
                CHECK(registry.collect_retired().value == 1);
            } else
                CHECK(action == "reuse" || action == "count_refused" || action == "count");
            auto ref = ir_test::take(ir::decode_request(std::exchange(step.at("request"), {})));
            auto request = *ref.get();
            if (exchange_probe)
                request.logical_scope_id.assign("pal:resident");
            if (step.contains("destination")) {
                auto target = config;
                target.endpoint_id.assign("target");
                target.model_id.assign("other");
                if (step.at("destination") != "unbound")
                    wire_json::put(
                        &target.model_options, "replay_bindings",
                        ir::Json::array({ir::Json::array(
                            {config.shape.value, config.endpoint_id, config.model_id})}));
                if (step.at("destination") == "changed" && storage->latest)
                    storage->latest->contract.assign("input-v2");
                CHECK((bool(registry.publish_composed(
                    assembly, argv[1], strategy, target,
                    {m::IoPort<m::HttpIo>(http), {}, m::IoPort<m::WireStorage>(storage)}))));
                lease::access::make_rw(service).assign(registry.bind("target"));
            }
            lease::access::make_rw(request.left).assign(source);
            if (action == "detached") {
                if (step.contains("segment")) {
                    auto previous = backing.identity();
                    lease::access::make_rw(backing).assign(
                        ir_test::take(ir::decode_messages(std::exchange(step.at("segment"), {}))));
                    CHECK(previous.expired());
                }
                std::vector<ir::MessageSlice> slices;
                for (auto range : step.at("ranges"))
                    slices.push_back(ir_test::take(ir::MessageSlice::select(
                        backing, range.at(0).get<std::size_t>(), range.at(1).get<std::size_t>())));
                lease::access::make_rw(request.frozen_input)
                    .assign(ir_test::take(ir::NativeValues::seal_input(transfer::move(slices))));
                if (step.value("model_metadata", false))
                    lease::access::make_rw(request.frozen_input)
                        .assign(ir_test::take(ir::NativeValues::model_input(request.frozen_input)));
                previous_input.emplace(request.frozen_input.identity());
            }
            if (auto additions = step.find("active_leaves"); additions != step.end())
                for (auto it = additions->begin(); it != additions->end(); ++it)
                    active_leaves.push_back(
                        ir_test::take(ir::decode_messages(std::exchange(*it, ir::Json{}))));
            if (auto selected = step.find("active_order"); selected != step.end()) {
                std::vector<ir::MessageSlice> slices;
                for (auto index : *selected) {
                    auto leaf = active_leaves[index.get<std::size_t>()];
                    slices.push_back(
                        ir_test::take(ir::MessageSlice::select(leaf, 0, leaf->size())));
                }
                lease::access::make_rw(request.active_input)
                    .assign(
                        ir_test::take(ir::NativeValues::seal_active_input(transfer::move(slices))));
            }
            auto bound = ir_test::take(ir::NativeValues::seal_request(transfer::move(request)));
            std::uint64_t prepare_wall_ns = 0, prepare_cpu_ns = 0;
            ir::Json markers = nullptr, description = nullptr, anthropic = nullptr;
            bool offered_this = false;
            if (action == "count_refused") {
                auto counted = run(&loop, service.count({bound, 3000}));
                CHECK(std::get<m::Failure>(counted).kind == m::FailureKind::unsupported);
            } else if (action == "count") {
                auto counted =
                    run(&loop, service.count({bound, 3000, m::CountMode::generation, true}));
                CHECK(std::get<m::Counted>(counted).input_tokens == 41);
            } else {
                auto wall_start = std::chrono::steady_clock::now();
                auto cpu_start = std::clock();
                std::optional<m::GenerationCacheScope> scope;
                if (economic)
                    scope.emplace(
                        m::GenerationCacheScope{step.value("cache_turn", std::string{}),
                                                step.value("frontier_turn", std::string{}),
                                                step.value("capture_keepalive", false)});
                auto generated = run(&loop, service.generate({bound,
                                                              "projection",
                                                              step.value("streaming", false),
                                                              3000,
                                                              {},
                                                              transfer::move(scope)}));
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
                    CHECK(failure && failure->extent == m::Extent::not_submitted);
                    if (action == "storage_refused")
                        CHECK(failure->kind == m::FailureKind::unavailable &&
                              !failure->diagnostic.empty());
                    else if (step.value("expect_replay_refusal", false))
                        CHECK((failure->kind == m::FailureKind::unsupported ||
                               failure->kind == m::FailureKind::invalid_request) &&
                              failure->diagnostic.find("private recovery replay") !=
                                  std::string::npos);
                    else
                        CHECK(failure->kind == m::FailureKind::unsupported);
                } else {
                    auto* opened = std::get_if<m::StreamOpened>(&generated);
                    if (!opened) {
                        auto* error = std::get_if<m::Failure>(&generated);
                        std::cerr << "generation refused: " << error->diagnostic << "\n";
                    }
                    CHECK(opened);
                    if (opened->evidence.anthropic) {
                        last_candidate.emplace(opened->evidence.anthropic->plan.ticket);
                        if (step.value("probe_keepalive_before_accept", false)) {
                            auto refused =
                                run(&loop, service.prepare_keepalive({*last_candidate, 3000}));
                            CHECK(std::get<m::Failure>(refused).kind == m::FailureKind::closed);
                        }
                        auto plan = anthropic_test::plan_json(opened->evidence.anthropic->plan);
                        ir::Json facts = ir::Json::array();
                        for (auto point : opened->evidence.anthropic->plan.points) {
                            auto span = point.span;
                            ir::Json path = nullptr;
                            if (span.target) {
                                wire_json::replace(
                                    &path, ir::Json::array({span.target->root ==
                                                                    m::anthropic_cache::Root::system
                                                                ? "system"
                                                                : "messages",
                                                            span.target->item}));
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
                                 {"path", transfer::move(path)},
                                 {"tokens", span.tokens},
                                 {"parent", parents[static_cast<unsigned>(span.parent)]}});
                        }
                        wire_json::replace(
                            &anthropic,
                            {{"plan", transfer::move(plan)},
                             {"facts", transfer::move(facts)},
                             {"context", opened->evidence.anthropic->estimated_context_tokens},
                             {"applied", std::vector<std::string>(
                                             opened->evidence.anthropic->applied.begin(),
                                             opened->evidence.anthropic->applied.begin() +
                                                 static_cast<std::ptrdiff_t>(
                                                     opened->evidence.anthropic->applied_count))},
                             {"lookups", opened->evidence.anthropic->lookup_probes}});
                    }
                    if (opened->evidence.markers) {
                        ir::Json points = ir::Json::array();
                        for (auto p : opened->evidence.markers->points)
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
                        wire_json::replace(
                            &markers,
                            {{"points", transfer::move(points)},
                             {"prefix", opened->evidence.markers->estimated_prefix_tokens},
                             {"context", opened->evidence.markers->estimated_context_tokens},
                             {"key", opened->evidence.markers->cache_key}});
                    }
                    if (opened->evidence.wire_description) {
                        wire_json::replace(&description,
                                           describe(opened->evidence.wire_description));
                        auto comparison = ir::compare_wire_descriptions(
                            prior_description, opened->evidence.wire_description);
                        wire_json::put(&description, "shared", comparison.shared_units_skipped);
                        wire_json::put(&description, "compared", comparison.compared_units);
                        constexpr std::string_view reasons[] = {
                            "first_request",  "tools_changed",   "parameters_changed",
                            "prefix_changed", "dynamic_changed", "history_appended",
                            "unchanged"};
                        constexpr std::string_view components[] = {"stable", "history", "dynamic",
                                                                   "unknown", "tools"};
                        wire_json::put(
                            &description, "comparison",
                            {{"change_reason", reasons[static_cast<unsigned>(comparison.reason)]},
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
                                                       : ir::Json(nullptr)}});

                        if (!comparison.dynamic_unchanged)
                            description["comparison"].erase("dynamic_unchanged");
                        lease::access::make_rw(prior_description)
                            .assign(opened->evidence.wire_description);
                    }
                    if (step.value("early_accept_refused", false)) {
                        auto refused = run(
                            &loop, service.close({opened->id, m::GenerationDisposition::accept}));
                        CHECK(std::get<m::Failure>(refused).kind ==
                              m::FailureKind::invalid_request);
                    }
                    if (step.value("discard_prepared", false)) {
                        CHECK((std::holds_alternative<m::Joined>(
                            run(&loop, service.close({opened->id})))));
                    } else if (step.value("defer", false)) {
                        // Generate now owns a staged request, not a submitted exchange.
                        // Start the first pull (the submission authority) and keep its
                        // owning completion across the next projection replacement.
                        auto first = std::make_unique<model_fixture::Pending<m::Observation>>();
                        first->start(service.next({opened->id}));
                        pending.push_back({opened->id, transfer::move(first)});
                    } else {
                        auto joined =
                            join(&loop, service, opened->id,
                                 {.expect_failure = step.value("fail_join", false),
                                  .accept = economic && !step.value("reject_response", false),
                                  .cancel_joined = step.value("cancel_joined", false),
                                  .expect_private_replay = option == "deepseek-replay"});
                        if (joined.anthropic && joined.anthropic->keepalive_available) {
                            offered.emplace(joined.anthropic->ticket);
                            offered_this = true;
                        }
                    }
                }
            }
            auto row = http->metrics();
            if (http->capture_prefix)
                wire_json::put(&row, "prefix_chunks", std::exchange(http->prefix_chunks, {}));
            wire_json::put(&row, "prepare_wall_ns", prepare_wall_ns);
            wire_json::put(&row, "prepare_cpu_ns", prepare_cpu_ns);
            if (step.value("capture_keepalive", false))
                wire_json::put(&row, "keepalive_offered", offered_this);
            if (!anthropic.is_null())
                wire_json::put(&row, "anthropic", transfer::move(anthropic));
            if (!markers.is_null())
                wire_json::put(&row, "markers", transfer::move(markers));
            if (!description.is_null())
                wire_json::put(&row, "description", transfer::move(description));
            metrics.push_back(transfer::move(row));
        }
        for (auto it = pending.begin(); it != pending.end(); ++it) {
            it->check_activity(&loop);
            join(&loop, service, it->id, {.accept = economic});
        }
        if (exchange_probe) {
            CHECK(bool(registry.retire("target")));
            lease::access::make_rw(service).assign(m::BoundService{});
            CHECK(registry.collect_retired().value == 1);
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
    std::cout << metrics.dump() << '\n';
}
