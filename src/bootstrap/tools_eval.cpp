#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include "bundle_deployment.hpp"
#include "runtime_root_lease.hpp"
#include "dialogue.hpp"
#include "native_tool_execution.hpp"
#include "sidecar_host.hpp"
#include "installed_plugin_registry.hpp"
#include "plugin_hub.hpp"
#include "receipt_watch.hpp"
#include "../prompt/model_projection.hpp"
#include "pal_native/model_host_port.hpp"
#include "pal_native/runtime_config.hpp"
#include <filesystem>
#include <pwd.h>
#include <unistd.h>
#include <cstdio>
#include <cmath>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native tools evaluation must use explicit outcomes
#endif

namespace pal::native_v1::bootstrap {
namespace {
namespace m = model;
using J = ir::Json;
struct Scenario {
    std::string prompt, turn;
    std::optional<std::string> endpoint;
    ir::Thinking level;
    double temperature;
    unsigned rounds;
    std::optional<ir::ToolCall> seed;
    J pin = nullptr;
};
std::optional<Scenario> read_scenario() {
    std::string bytes;
    char buffer[8192];
    while (auto count = std::fread(buffer, 1, sizeof(buffer), stdin)) {
        if (bytes.size() + count > 1024 * 1024)
            return {};
        bytes.append(buffer, count);
    }
    if (std::ferror(stdin))
        return {};
    auto parsed = ir::parse_json(bytes);
    auto* raw = std::get_if<J>(&parsed);
    if (!raw || !raw->is_object())
        return {};
    auto const* input = &*raw;
    for (auto name : {"version", "prompt", "turn", "reasoning"})
        if (!input->contains(name) || !(*input)[name].is_string() ||
            (*input)[name].get_ptr<const std::string*>()->empty())
            return {};
    if ((*input)["version"] != "pal.tools-case.v1" || !input->contains("temperature") ||
        !(*input)["temperature"].is_number() || !input->contains("rounds") ||
        !(*input)["rounds"].is_number_integer() || (*input)["rounds"] < 1 ||
        (*input)["rounds"] > 1000)
        return {};
    Scenario scenario{(*input)["prompt"].get<std::string>(),
                      (*input)["turn"].get<std::string>(),
                      {},
                      ir::Thinking::off,
                      (*input)["temperature"].get<double>(),
                      (*input)["rounds"].get<unsigned>(),
                      {}};
    if (!std::isfinite(scenario.temperature))
        return {};
    bool found = false;
    for (auto [name, value] : {std::pair{"off", ir::Thinking::off},
                               {"minimal", ir::Thinking::minimal},
                               {"low", ir::Thinking::low},
                               {"medium", ir::Thinking::medium},
                               {"high", ir::Thinking::high},
                               {"xhigh", ir::Thinking::xhigh},
                               {"max", ir::Thinking::max}}) {
        if ((*input)["reasoning"] == name) {
            scenario.level = value;
            found = true;
            break;
        }
    }
    if (!found)
        return {};
    if (input->contains("endpoint") && !(*input)["endpoint"].is_null()) {
        if (!(*input)["endpoint"].is_string() || (*input)["endpoint"] == "")
            return {};
        scenario.endpoint.emplace((*input)["endpoint"].get<std::string>());
    }
    if (input->contains("seed") && !(*input)["seed"].is_null()) {
        auto const* seed = &(*input)["seed"];
        if (!seed->is_object() || !seed->contains("name") || !(*seed)["name"].is_string() ||
            (*seed)["name"] == "" || !seed->contains("args") || !(*seed)["args"].is_object())
            return {};
        scenario.seed.emplace(
            ir::ToolCall{"eval-seed", (*seed)["name"].get<std::string>(), (*seed)["args"]});
    }
    if (input->contains("pin") && !(*input)["pin"].is_null()) {
        auto const* pin = &(*input)["pin"];
        if (!pin->is_object() || !pin->contains("digest") || !(*pin)["digest"].is_string() ||
            !pin->contains("tools") || !(*pin)["tools"].is_array())
            return {};
        wire_json::replace(&scenario.pin, *pin);
    }
    return scenario;
}

// A copyable callback may only post a receipt. The unique write lease
// stays on this cold owner loop until the tool host has quiesced.
template <class T> class ReceiptSlot {
    struct Store {
        std::optional<T> result;
        std::optional<T> take() noexcept {
            return std::exchange(result, {});
        }
    };
    struct Delivery {
        mutable lease::access::exclusive_access<Store> writer;
        void post(T result) const noexcept {
            writer->result.emplace(transfer::move(result));
        }
    };
    Store store_;
    Delivery delivery_{lease::access::make_rw(store_)};
    lease::access::shared_access<Delivery const> port_ =
        lease::access::make_ro(std::as_const(delivery_));

  public:
    ReceiptSlot() = default;
    ReceiptSlot(ReceiptSlot const&) = delete;
    auto port() const {
        return port_;
    }
    std::optional<T> wait(uv_loop_t* loop) {
        while (!delivery_.writer->result) {
            if (!uv_run(loop, UV_RUN_ONCE) && !delivery_.writer->result)
                return {};
        }
        return delivery_.writer->take();
    }
};
struct Evaluation {
    uv_loop_t loop{};
    m::ModelHostPort host{4};
    ReceiptSlot<bool> shutdown;
    ReceiptSlot<ToolCallOutcome> completion;
    std::unique_ptr<ToolFacetRetirement> retirement;
    std::unique_ptr<NativeToolExecutionHost> tools;
    std::optional<m::replay::CatalogBinding> binding;
    bool stream = false;
    std::vector<ir::Message> messages;
    J trace = {{"version", "pal.tools-trace.v1"},
               {"calls", J::array()},
               {"usage", J::array()},
               {"tools", J::array()},
               {"seed", nullptr},
               {"truncated", false}};
    char const* stage = "initialization";
    bool configure(std::string root, Scenario const* scenario, LanguagePortFactory* ports) {
        std::error_code ec;
        stage = "database";
        if (!host.status() || !std::filesystem::is_regular_file(root + "/pal.sqlite3", ec) || ec)
            return false;
        stage = "bundle";
        auto bundle = read_native_bundle();
        auto* inventory = std::get_if<BundleInventory>(&bundle);
        if (!inventory)
            return false;
        config::Owner config(root + "/config.toml");
        auto configuration = config.dialogue();
        auto* cfg = std::get_if<config::DialogueConfig>(&configuration);
        if (!cfg)
            return false;
        inventory->query.default_recovery_attempts = cfg->recovery_attempts;
        stage = "secret_store";
        auto* user = getpwuid(getuid());
        char hostname[256]{};
        if (!user || !user->pw_name || gethostname(hostname, sizeof(hostname)) || hostname[255] ||
            !std::holds_alternative<m::Joined>(
                host.configure_secrets({root, user->pw_name, hostname})))
            return false;
        stage = "catalogue";
        if (!host.apply_settings(m::settings::Configure{root + "/pal.sqlite3"}))
            return false;
        auto committed = host.configure_persisted_catalogue(
            {0, std::get<BundleInventory>(transfer::move(bundle)).query});
        auto* published = std::get_if<m::HostCatalogReceipt>(&committed);
        if (!published || published->code != m::HostCatalogCode::ok)
            return false;
        auto gen = published->generation;
        stage = "endpoint";
        auto timestamp = dialogue_timestamp();
        if (!timestamp)
            return false;
        auto selection = host.capture_catalogue_settings({gen, false, *transfer::move(timestamp)});
        if (selection.code != m::HostCatalogCode::ok || !selection.setting.storage ||
            !selection.setting.view)
            return false;
        auto route = host.read_catalogue_binding({gen, scenario->endpoint, false});
        if (route.code != m::HostCatalogCode::ok || !route.binding ||
            (scenario->endpoint && route.binding->endpoint != *scenario->endpoint))
            return false;
        stream = route.supports_streaming;
        binding.emplace(transfer::move(route).binding.value());
        auto view = host.read_catalogue_view({gen});
        if (view.code != m::HostCatalogCode::ok)
            return false;
        for (auto entry = view.entries.cbegin(); entry != view.entries.cend(); ++entry)
            if (entry->endpoint == binding->endpoint)
                wire_json::put(&trace, "model", entry->model);
        if (!trace.contains("model"))
            return false;
        wire_json::put(&trace, "endpoint", binding->endpoint);
        wire_json::put(&trace, "binding_digest", binding->digest);
        stage = "tools";
        if (!std::filesystem::is_regular_file(root + "/config/native_tool_providers.json", ec) ||
            ec)
            return false;
        auto observed = observe_installed_plugin_registry(root);
        auto* roster = std::get_if<config::plugins::Roster>(&observed);
        if (!roster || !roster->missing.empty())
            return false;
        PluginHub plugins;
        plugins.discover(roster);
        NativeToolHostOptions options;
        auto scope = ports->create_tool_facet(root, plugins.prepare(&options));
        lease::access::make_rw(retirement).assign(std::exchange(scope.retirement, {}));
        if (!scope.facet || !retirement)
            return false;
        lease::access::make_rw(options.facet).assign(transfer::move(scope).facet);
        options.snapshot_root.assign(root + "/data/result-snapshots");
        auto created = NativeToolExecutionHost::create(&loop, transfer::move(options));
        auto* value = std::get_if<std::unique_ptr<NativeToolExecutionHost>>(&created);
        if (!value || !*value || !(*value)->has_tools())
            return false;
        lease::access::make_rw(tools).assign(
            std::get<std::unique_ptr<NativeToolExecutionHost>>(transfer::move(created)));
        auto frozen = tools->frozen_tools();
        auto definitions = ir::tool_definitions(&frozen);
        for (auto def = definitions.begin(); def != definitions.end(); ++def)
            trace["tools"].push_back({{"name", def->name},
                                      {"description", def->description},
                                      {"input_schema", def->input_schema}});
        // The first case freezes the endpoint and wire surface for the suite.
        // Check before a seed effect or model submission in each later process.
        stage = "case_binding";
        return scenario->pin.is_null() || (scenario->pin["digest"] == binding->digest &&
                                           scenario->pin["tools"] == trace["tools"]);
    }
    bool close() {
        bool clean = true;
        if (tools) {
            tools->quiesce([sink = shutdown.port()] { sink->post(true); });
            if (!shutdown.wait(&loop))
                return false;
            tools.reset();
        }
        if (retirement)
            clean = retirement->close();
        retirement.reset();
        messages.clear();
        binding.reset();
        if (!host.shutdown())
            clean = false;
        return !uv_loop_close(&loop) && clean;
    }
    template <class Result> std::optional<Result> join(m::ModelAsyncInput command) {
        auto opened = host.begin_native_async(transfer::move(command));
        if (!opened.status || opened.fd < 0)
            return {};
        ReceiptWatch watch(&loop);
        if (watch.arm(opened.fd))
            return {};
        while (!watch.ready())
            if (!uv_run(&loop, UV_RUN_ONCE) && !watch.ready())
                return {};
        if (watch.take())
            return {};
        auto taken = host.take_native_async(opened.ticket);
        if (!taken.status || !taken.value)
            return {};
        auto* result = std::get_if<Result>(&*taken.value);
        if (!result)
            return {};
        return std::get<Result>(transfer::move(taken).value.value());
    }
    ir::ResponseRef generate(Scenario const* scenario, unsigned round) {
        stage = "projection";
        auto batch = ir::NativeValues::seal_messages(messages);
        auto* pin = std::get_if<ir::MessageBatch>(&batch);
        if (!pin)
            return {};
        auto slice = ir::MessageSlice::select(std::get<ir::MessageBatch>(transfer::move(batch)), 0,
                                              messages.size());
        auto* selected = std::get_if<ir::MessageSlice>(&slice);
        if (!selected)
            return {};
        auto active = ir::NativeValues::seal_active_input(
            {std::get<ir::MessageSlice>(transfer::move(slice))});
        auto* input = std::get_if<ir::ActiveInput>(&active);
        if (!input)
            return {};
        auto const* b = &*binding;
        m::budget::Input request{
            .key = {b->endpoint, scenario->turn},
            .boundary = m::budget::BoundaryProfile{b->generation, b->digest},
            .preamble = "[]",
            .stable = {},
            .right = "",
            .frozen_tools = tools->frozen_tools(),
            .surface =
                m::budget::Surface{
                    ir::Policy{.temperature = scenario->temperature}, {}, scenario->turn, "", ""},
            .active_input = *input};
        m::HostGenerationPolicyQuery query{b->endpoint,
                                           b->digest,
                                           b->generation,
                                           {1024,
                                            scenario->level,
                                            {},
                                            {},
                                            ir::ThinkingSelection::configured,
                                            {m::policy::Configured::selected, {}}},
                                           {},
                                           false,
                                           ""};
        stage = "preparation";
        auto prepared = host.prepare_catalogue_request(
            {query,
             {transfer::move(request), {0, 0, 0, 16, 0, 0, false, false, false, true}},
             false,
             true,
             true,
             true});
        m::CountProjection layout{.preamble = "[]", .leading = {}, .active_input = *input};
        auto bound = prompt::ModelProjection::bind_receipt(query, *input, transfer::move(layout),
                                                           transfer::move(prepared), 30000, stream);
        auto* opening = std::get_if<m::BoundGenerateOpening>(&bound);
        if (!opening)
            return {};
        stage = "generation";
        auto result = join<m::HostGenerateResult>(
            m::BoundRetainedGenerate{std::get<m::BoundGenerateOpening>(transfer::move(bound)),
                                     scenario->turn + ":" + std::to_string(round), stream});
        if (!result)
            return {};
        auto* opened = std::get_if<m::HostOpened>(&*result);
        if (!opened) {
            if (auto* failure = std::get_if<m::Failure>(&*result))
                std::fprintf(stderr, "model failure kind=%d extent=%d\n", int(failure->kind),
                             int(failure->extent));
            return {};
        }
        std::optional<ir::ResponseRef> response;
        stage = "observation";
        for (;;) {
            auto observation = join<m::Observed>(m::AsyncObserve{opened->id, stream});
            if (!observation)
                break;
            auto event = transfer::move(observation).value().raw().value;
            if (auto* failure = std::get_if<m::Failure>(&event))
                std::fprintf(stderr, "model failure kind=%d extent=%d\n", int(failure->kind),
                             int(failure->extent));
            if (std::holds_alternative<m::Completed>(event)) {
                response.emplace(std::get<m::Completed>(transfer::move(event)).response);
                break;
            }
            if (!std::holds_alternative<m::Activity>(event) &&
                !std::holds_alternative<m::TextDelta>(event))
                break;
        }
        // Evaluation has no resident cache turn. Close joins and releases the
        // stream without transferring it to the resident keepalive owner.
        if (!std::holds_alternative<m::Joined>(host.close(opened->id))) {
            stage = "stream_close";
            return {};
        }
        return transfer::move(response).value_or(ir::ResponseRef{});
    }
    std::uint64_t sequence = 0;
    bool stop = false;
    static std::string_view retry_name(execution::Retry retry) {
        using R = execution::Retry;
        switch (retry) {
        case R::safe:
            return "safe";
        case R::correct_input:
            return "correct_input";
        case R::do_not_retry:
            return "do_not_retry";
        case R::reconcile_first:
            return "reconcile_first";
        }
        return {};
    }
    static std::string_view effect_name(ir::Effect effect) {
        using E = ir::Effect;
        switch (effect) {
        case E::none:
            return "none";
        case E::not_started:
            return "not_started";
        case E::not_applied:
            return "not_applied";
        case E::applied:
            return "applied";
        case E::unknown:
            return "unknown";
        }
        return {};
    }
    void append(ir::Role role, ir::Part part, std::string id) {
        ir::Message message;
        message.role = role;
        message.parts.emplace_back(transfer::move(part));
        message.message_id.assign(transfer::move(id));
        messages.emplace_back(transfer::move(message));
    }
    bool invoke(std::string turn, ir::ToolCall call, unsigned round, std::size_t index,
                std::size_t count) {
        stage = "tool_submission";
        auto admitted = tools->submit_call({transfer::move(turn),
                                            call.call_id,
                                            call.name,
                                            call.arguments,
                                            round,
                                            {index, count, sequence++},
                                            true},
                                           [sink = completion.port()](ToolCallOutcome reply) {
                                               sink->post(transfer::move(reply));
                                           });
        if (admitted != Enqueue::queued)
            return false;
        stage = "tool_completion";
        auto outcome = completion.wait(&loop);
        if (!outcome)
            return false;
        auto* result = std::get_if<ToolCallResult>(&*outcome);
        if (!result) {
            if (std::holds_alternative<ToolTransform>(*outcome)) {
                stage = "tool_requires_model";
                return false;
            }
            auto const* failure = &std::get<Fault>(*outcome);
            std::fprintf(stderr, "tool failure kind=%d extent=%d\n", int(failure->kind),
                         int(failure->extent));
            return false;
        }
        auto settle = [this, result](ToolFacetDeliveryAction action) {
            ReceiptSlot<bool> delivery;
            result->settle(action, [sink = delivery.port()](bool ok) { sink->post(ok); });
            return delivery.wait(&loop).value_or(false);
        };
        auto abort = [this, settle] {
            if (!settle(ToolFacetDeliveryAction::abort))
                stage = "tool_abort";
            return false;
        };
        stage = "tool_result";
        auto decoded = ir::decode_authored_tool_result(std::exchange(result->result, {}));
        auto* value = std::get_if<ir::ToolResult>(&decoded);
        if (!value || value->call_id != call.call_id || !ir::valid_utf8(value->content))
            return abort();
        J row = {{"round", round},
                 {"provider_alias", call.name},
                 {"args", call.arguments},
                 {"ok", value->ok},
                 {"status", value->status},
                 {"result_kind", ""},
                 {"effect", ""},
                 {"retry", ""},
                 {"structured", value->structured ? *value->structured : J(nullptr)}};
        if (auto receipt = result->receipt) {
            if (!receipt->valid(value->ok))
                return abort();
            wire_json::put(&row, "result_kind",
                           receipt->kind == InvocationKind::complete   ? "complete"
                           : receipt->kind == InvocationKind::rejected ? "rejected"
                                                                       : "failed");
            wire_json::put(&row, "effect", effect_name(receipt->effect));
            if (receipt->retry)
                wire_json::put(&row, "retry", retry_name(*receipt->retry));
        }
        // This private transcript is the publication target. Seed evidence is
        // evaluator input, never fabricated assistant history.
        auto prior = messages.size();
        if (!round) {
            J seed = {{"name", call.name}, {"args", call.arguments}};
            append(ir::Role::user,
                   ir::Text{"Evaluator seed call: " + seed.dump() + "\nObserved result:\n" +
                            value->content},
                   "seed");
        } else {
            wire_json::put(&row, "text", value->content);
            append(ir::Role::tool, std::get<ir::ToolResult>(transfer::move(decoded)),
                   "tool-" + std::to_string(sequence));
        }
        stage = "tool_commit";
        if (!settle(ToolFacetDeliveryAction::commit)) {
            messages.resize(prior);
            return abort();
        }
        if (round)
            trace["calls"].push_back(transfer::move(row));
        else
            wire_json::put(&trace, "seed", transfer::move(row));
        stage = "tool_ack";
        if (!settle(ToolFacetDeliveryAction::acknowledge))
            return false;
        stop |= result->stop_after_batch || result->finalization_required;
        return true;
    }
    bool run(Scenario const* scenario) {
        append(
            ir::Role::system,
            ir::Text{
                "Complete the task with the available tools. Use exact aliases. "
                "Indirect tools must be discovered and invoked with call_tool. "
                "Follow retry/effect guidance and never retry an unknown non-idempotent effect."},
            "system");
        append(ir::Role::user, ir::Text{scenario->prompt}, "user");
        if (scenario->seed) {
            auto turn = scenario->turn + ":seed";
            if (!tools->begin_turn(turn))
                return false;
            bool success = invoke(turn, *scenario->seed, 0, 0, 1);
            if (success)
                tools->seal_batch(turn);
            tools->end_turn(turn);
            if (!success)
                return false;
            sequence = 0;
        }
        if (!tools->begin_turn(scenario->turn))
            return false;
        bool ok = rounds(scenario);
        tools->end_turn(scenario->turn);
        return ok;
    }
    bool rounds(Scenario const* scenario) {
        for (unsigned round = 1; round <= scenario->rounds && !stop; ++round) {
            auto response = generate(scenario, round);
            if (!response)
                return false;
            auto const* usage = &response->usage;
            trace["usage"].push_back(
                {{"input_tokens", usage->input_tokens},
                 {"output_tokens", usage->output_tokens},
                 {"cached_input_tokens", usage->cached_input_tokens},
                 {"uncached_input_tokens", usage->uncached_input_tokens},
                 {"cache_write_input_tokens", usage->cache_write_input_tokens},
                 {"reasoning_tokens", usage->reasoning_tokens},
                 {"reported", usage->reported},
                 {"reasoning_tokens_reported", usage->reasoning_tokens_reported},
                 {"message_count", messages.size()}});
            if (response->finish_reason == ir::Finish::length ||
                response->finish_reason == ir::Finish::compact_required)
                wire_json::put(&trace, "truncated", true);
            messages.push_back(response->message);
            std::vector<ir::ToolCall> calls;
            for (auto part = response->message.parts.begin(); part != response->message.parts.end();
                 ++part)
                if (auto* call = std::get_if<ir::ToolCall>(&*part))
                    calls.push_back(*call);
            if (calls.empty())
                break;
            std::size_t count = calls.size(), index = 0;
            for (auto call : transfer::Drain{transfer::move(calls)})
                if (!invoke(scenario->turn, transfer::move(call), round, index++, count))
                    return false;
            tools->seal_batch(scenario->turn);
        }
        stage = "transcript";
        wire_json::put(&trace, "messages", J::array());
        for (auto message = messages.cbegin(); message != messages.cend(); ++message) {
            auto encoded = ir::encode_message(&*message);
            auto* item = std::get_if<J>(&encoded);
            if (!item)
                return false;
            trace["messages"].push_back(std::get<J>(transfer::move(encoded)));
        }
        return true;
    }
};
}
int run_tools_eval(std::string root, std::string python, std::vector<std::string> paths) {
    auto scenario = read_scenario();
    if (!scenario)
        return 2;
    std::error_code ec;
    root.assign(std::filesystem::canonical(root, ec).string());
    if (ec)
        return 2;
    auto lease = RuntimeRootLease::acquire(root);
    auto* guard = std::get_if<RuntimeRootLease>(&lease);
    if (!guard || guard->endpoint_migration_fence()) {
        std::fputs("tools evaluation failed at runtime_lease\n", stderr);
        return 1;
    }
    auto ports = make_sidecar_ports({transfer::move(python), transfer::move(paths)}, root);
    if (!ports)
        return 1;
    Evaluation eval;
    if (uv_loop_init(&eval.loop))
        return 1;
    bool ok = eval.configure(transfer::move(root), &*scenario, ports.get());
    if (ok) {
        ok = eval.run(&*scenario);
    }
    bool joined = eval.close();
    bool retired = ports->retire(joined);
    ports.reset();
    if (!guard->close().ok() || !joined || !retired) {
        std::fputs("tools evaluation cleanup failed\n", stderr);
        return 1;
    }
    if (ok) {
        auto output = eval.trace.dump();
        return std::fwrite(output.data(), 1, output.size(), stdout) == output.size() &&
                       !std::fflush(stdout)
                   ? 0
                   : 1;
    }
    std::fprintf(stderr, "tools evaluation failed at %s\n", eval.stage);
    return 1;
}
}
