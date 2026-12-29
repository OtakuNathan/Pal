#include <pal_native/storage/owner.hpp>
#include <pal_native/transfer.hpp>
#include <pal_native/interop/posix/open/flags.hpp>
#include "abi/sqlite/hooks.hpp"
#include "loop_receipt.hpp"
#include "loopback_model_server.hpp"
#include <pal_native/interop/posix/open/file.hpp>
#include <pal_native/loop_commands.hpp>
#include <pal_native/bind_once.hpp>
#include "../../../src/detail/notification.hpp"
#include <array>
#include <lease/lease.hpp>
#include <pal_native/json_write.hpp>
#include "fixture_text_sink.hpp"
#include <utility>
#include <fcntl.h>
#include "../../../src/bootstrap/tool_group_abort.hpp"
#include "../../../src/bootstrap/tool_failure.hpp"
#include <sqlite3.h>
#include "../../../src/bootstrap/dialogue.hpp"
#include "../../../src/bootstrap/dialogue_effects.hpp"
#include "../../../src/bootstrap/native_tool_execution.hpp"
#include "../../../src/bootstrap/recall_tool.hpp"
#include "../../../src/persistence/runtime_key.hpp"
#include "pal_native/resident.hpp"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <poll.h>
#include <source_location>
#include <string>
#include <thread>
#include <unistd.h>
#include <uv.h>
#include <vector>
namespace transfer = pal::native_v1::transfer;

namespace n = pal::native_v1;
namespace b = pal::native_v1::bootstrap;
namespace m = pal::native_v1::model;
namespace p = pal::native_v1::persistence;
namespace ir = pal::native_v1::ir;
namespace ex = pal::native_v1::execution;
namespace h = pal::native_v1::history;

namespace wire_json = n::wire_json;
namespace {
void check(bool ok, std::source_location where) {
    if (!ok) {
        std::cerr << "native tool execution driver failed at line " << where.line() << '\n';
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

template <class T, class V> T take(V value, std::source_location where) {
    check(std::holds_alternative<T>(value), where);
    return std::get<T>(transfer::move(value));
}
b::ColdRestoreInput descriptors(std::string shape) {
    return {{"pal:resident",
             {{"memory", "6", {"6"}, 100}, {"execution", "2", {"2"}, 200}},
             p::manifest::Mode::compile,
             {},
             {}},
            {transfer::move(shape)},
            ""};
}
const std::string kDigest(64, 'c');

using fixture::LoopbackModelServer;
struct CallSpec {
    std::string id, name, args_json;
};

std::string completion_calls(std::string id, std::vector<CallSpec> calls) {
    ir::Json tool_calls = ir::Json::array();
    for (auto c : calls) {
        tool_calls.push_back({{"id", c.id},
                              {"type", "function"},
                              {"function", {{"name", c.name}, {"arguments", c.args_json}}}});
    }
    ir::Json doc = {
        {"id", id},
        {"object", "chat.completion"},
        {"model", "offline"},
        {"choices", ir::Json::array({{{"index", 0},
                                      {"message",
                                       {{"role", "assistant"},
                                        {"content", nullptr},
                                        {"tool_calls", transfer::move(tool_calls)}}},
                                      {"finish_reason", "tool_calls"}}})},
        {"usage", {{"prompt_tokens", 16}, {"completion_tokens", 8}, {"total_tokens", 24}}}};
    return doc.dump();
}

std::string completion_text(std::string id, std::string text) {
    ir::Json doc = {
        {"id", id},
        {"object", "chat.completion"},
        {"model", "offline"},
        {"choices", ir::Json::array({{{"index", 0},
                                      {"message", {{"role", "assistant"}, {"content", text}}},
                                      {"finish_reason", "stop"}}})},
        {"usage", {{"prompt_tokens", 24}, {"completion_tokens", 8}, {"total_tokens", 32}}}};
    return doc.dump();
}

m::MountInput make_mount(std::string dir, std::string url, std::string shape) {
    auto root = std::filesystem::path(dir);
    return {(root / ("pal_model_" + shape + ".so")).string(),
            "endpoint",
            "offline",
            transfer::move(url),
            shape,
            "scope",
            "{}",
            "",
            {},
            true,
            (root / "pal_model_default_assembly.so").string(),
            (root / "pal_model_common_strategies.so").string()};
}

std::uint64_t configure_owner(b::DialogueOwner* owner, m::MountInput config) {
    m::HostEndpointFacts endpoint{"endpoint", kDigest, "fixture-origin", false, false, false,
                                  {},         {}};
    endpoint.replay_policy.emplace(m::replay::Policy{
        {config.shape, "endpoint", "offline"},
        endpoint.replay_origin,
        {},
        {},
        {},
        false,
        {},
        m::replay::HistoryAdmission{false, false, false, false, false, false, false, false}});
    endpoint.replay_policy->accepted.insert(endpoint.replay_policy->target);
    endpoint.declared_levels.assign({"off"});
    endpoint.replay_policy->levels.insert("off");
    endpoint.generation_rules.emplace(
        m::HostGenerationRules{64, {}, std::vector<std::string>{"off"}, "off"});
    endpoint.budget_rules.emplace(m::HostBudgetRules{8192, 8192, 8192, 8192, false});
    endpoint.recovery_rules.emplace(m::HostRecoveryRules{false, 0, 0, 0});
    endpoint.access.emplace(
        m::HostAccessSelection{config.assembly_image,
                               {config.endpoint_id, config.model_id, config.base_url, config.shape,
                                "local_provider_auth", "http", "", ""}});
    endpoint.mount.emplace(transfer::move(config));
    auto configured = take<m::HostCatalogReceipt>(owner->configure({0, {transfer::move(endpoint)}}),
                                                  std::source_location::current());
    CHECK(configured.code == m::HostCatalogCode::ok);
    return configured.generation;
}

int wait_fd(int fd) {
    pollfd waiter{fd, POLLIN, 0};
    int status;
    do {
        status = ::poll(&waiter, 1, 5000);
    } while (status < 0 && errno == EINTR);
    return status > 0 && (waiter.revents & (POLLIN | POLLHUP)) ? 0 : EIO;
}

std::string make_temp_dir(std::string suffix) {
    auto dir = std::filesystem::temp_directory_path() /
               ("pal-native-tool-exec-" + suffix + "-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    CHECK(!ec);
    return dir.string();
}

struct RunOut {
    std::vector<b::DialogueTextDelivery> outbox;
    std::vector<b::DialogueTextSettlement> settlements;
    std::vector<b::DialogueTextDiagnostic> diagnostics;
};

struct Trace final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, Trace> observer_slot_{this};

  public:
    [[nodiscard]] auto bind_observer() {
        return observer_slot_.bind_observer();
    }
    n::detail::Notification released;
    void observe(n::Trace value) noexcept {
        if (std::holds_alternative<n::TraceEvent<n::Mark::released, n::Lease>>(value.observation))
            CHECK(released.try_notify());
    }
};

struct Sink final {
    lease::access::exclusive_access<RunOut> out;
    explicit Sink(decltype(out) o) : out(transfer::move(o)) {}
    n::Reply::Result enqueue(b::DialogueTextDelivery delivery) noexcept {
        auto id = "local-" + delivery.message;
        out->outbox.push_back(transfer::move(delivery));
        return n::OutboxAccepted{transfer::move(id)};
    }
    void preview(b::DialogueTextDelivery) noexcept {}
    void diagnose(b::DialogueTextDiagnostic d) noexcept {
        out->diagnostics.push_back(transfer::move(d));
    }
    void settled(b::DialogueTextSettlement s) noexcept {
        out->settlements.push_back(transfer::move(s));
    }
};

template <class Build>
RunOut run_with_host(std::string lib_dir, std::string root, std::string server_url,
                     Build build_options, std::string shape) {
    Trace trace;
    struct Service final {
      private:
        ::pal::native_v1::ResidentSlot<::pal::native_v1::LoopService, Service> service_slot_{this};

      public:
        [[nodiscard]] auto bind_service() {
            return service_slot_.bind_service();
        }
        b::DialogueTextEffects port;
        RunOut out;
        std::string root, lib_dir, url, shape;
        Build build_options;
        std::optional<b::DialogueClose> closure;

        Service(std::string r, std::string l, std::string u, std::string s, Build fn)
            : root(transfer::move(r)), lib_dir(transfer::move(l)), url(transfer::move(u)),
              shape(transfer::move(s)), build_options(transfer::move(fn)) {}

        bool attach(uv_loop_s* loop) noexcept {
            auto key = p::runtime_key::resolve(root, p::runtime_key::Policy::create_if_pristine);
            CHECK(key.failure.ok() && key.key);
            auto owner = std::make_unique<b::DialogueOwner>(root, transfer::move(key).key.value(),
                                                            descriptors(shape), 4);
            auto step = owner->start();
            while (auto* wait = std::get_if<b::DialogueWait>(&step)) {
                CHECK(wait_fd(wait->fd) == 0);
                auto next = owner->advance(wait->ticket);
                lease::access::make_rw(step).assign(transfer::move(next));
            }
            CHECK(std::holds_alternative<b::DialogueStarted>(step));
            auto generation = configure_owner(owner.get(), make_mount(lib_dir, url, shape));
            m::HostGenerationPolicyQuery policy{"endpoint",
                                                kDigest,
                                                generation,
                                                {64,
                                                 {},
                                                 {},
                                                 {},
                                                 ir::ThinkingSelection::lowest_supported,
                                                 {m::policy::Configured::selected, {}}},
                                                {},
                                                false,
                                                ""};
            ir::Policy surface_policy;
            surface_policy.tool_choice.assign("none");
            b::DialogueTextRecipe recipe{
                transfer::move(policy),
                {transfer::move(surface_policy), "", "pal:resident", "", ""},
                {0, 0, 0, 16, 0, 0, false, false, false, true},
                {{{"identity", "system", "", "", 0, 0, true, false, false},
                  {"private.identity", "", false, false},
                  std::string{"native exec prompt"},
                  {}}},
                {{{"identity", "system", "", "", 0, 0, true, false, false},
                  {"private.identity", "", false, false},
                  std::nullopt,
                  {}}},
                5000,
                false,
                5000,
                "UTC",
                false};
            CHECK((port.attach(loop, transfer::move(owner), transfer::move(recipe),
                               b::fixture::text_sink<Sink>(lease::access::make_rw(out)))));
            auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
                b::NativeToolExecutionHost::create(loop, build_options()),
                std::source_location::current());
            CHECK(host->has_tools());
            CHECK(
                port.bind_tool_port(b::NativeToolExecutionHost::publish(n::transfer::move(host))));
            return true;
        }
        void shutdown() noexcept {
            closure.emplace(port.detach());
        }
    } service(transfer::move(root), transfer::move(lib_dir), transfer::move(server_url),
              transfer::move(shape), transfer::move(build_options));

    auto resident = take<std::unique_ptr<n::Resident>>(
        n::Resident::create(
            {16, 32, 2},
            {service.port.bind_effects(), trace.bind_observer(), {}, service.bind_service()}),
        std::source_location::current());
    CHECK((resident->post(n::UserInput{"turn-1", std::string{"use native tools"}, "binding-1"}) ==
           n::Enqueue::queued));
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (!trace.released.sent() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(trace.released.sent());
    auto drain = resident->stop_and_join();
    CHECK(drain.clean && drain.unresolved.empty() && !drain.terminal_close && service.closure &&
          service.closure->closed);
    return std::exchange(service.out, {});
}

void test_pure_native_discovery_and_execution(std::string lib_dir) {
    auto dir = make_temp_dir("pure-native");
    LoopbackModelServer server([](unsigned round, std::string body) {
        if (round == 1) {
            // Frozen wire tools must include call_tool, man_tool, native_ping, search_tools (NOT secret_calc directly!)
            auto parsed = ir::parse_json(body);
            CHECK(std::holds_alternative<ir::Json>(parsed));
            auto tools = std::get<ir::Json>(parsed)["tools"];
            CHECK(tools.is_array() && tools.size() == 4);
            CHECK(tools[0]["function"]["name"] == "call_tool");
            CHECK(tools[1]["function"]["name"] == "man_tool");
            CHECK(tools[2]["function"]["name"] == "native_ping");
            CHECK(tools[3]["function"]["name"] == "search_tools");
            return completion_calls("cmpl-1", {{"c1", "search_tools", R"({"query":"calc"})"}});
        }
        if (round == 2) {
            CHECK(body.find("secret_calc") != std::string::npos);
            return completion_calls("cmpl-2", {{"c2", "man_tool", R"({"alias":"secret_calc"})"}});
        }
        if (round == 3) {
            CHECK(body.find("native:math.calc") != std::string::npos);
            return completion_calls(
                "cmpl-3",
                {{"c3", "call_tool", R"({"alias":"secret_calc","arguments":{"a":19,"b":23}})"},
                 {"c4", "native_ping", R"({"msg":"hello"})"},
                 {"malformed", "call_tool", R"({"alias":"secret_calc","arguments":[]})"}});
        }
        CHECK(body.find("invalid_arguments") != std::string::npos);
        CHECK(body.find("42") != std::string::npos);
        CHECK(body.find("pong:hello") != std::string::npos);
        return completion_text("cmpl-4", "Answer is 42 and pong:hello.");
    });

    auto out = run_with_host(
        lib_dir, dir, server.url(),
        []() {
            b::NativeToolHostOptions opts;
            ir::ToolDefinition ping_def{
                "native_ping",
                "Ping directly",
                {{"type", "object"}, {"properties", {{"msg", {{"type", "string"}}}}}}};
            opts.native_tools.push_back({b::ToolSchedule::serial,
                                         transfer::move(ping_def),
                                         "native:net.ping",
                                         "net",
                                         "Direct ping",
                                         {"net"},
                                         ex::Mode::direct,
                                         [](b::ToolCallRequest req) {
                                             b::ToolCallResult r;
                                             r.result.value.call_id.assign(req.call_id);
                                             r.result.value.name.assign(req.tool_name);
                                             r.result.value.content.assign(
                                                 "pong:" + req.arguments["msg"].get<std::string>());
                                             r.result.value.ok = true;
                                             r.result.value.status.assign("ok");
                                             r.provider_id.assign("native.ping");
                                             return b::ToolCallOutcome{transfer::move(r)};
                                         }});
            ir::ToolDefinition calc_def{
                "secret_calc",
                "Add two integers",
                {{"type", "object"},
                 {"properties", {{"a", {{"type", "integer"}}}, {"b", {{"type", "integer"}}}}}}};
            opts.native_tools.push_back({b::ToolSchedule::serial,
                                         transfer::move(calc_def),
                                         "native:math.calc",
                                         "math",
                                         "Add two integers",
                                         {"math"},
                                         ex::Mode::indirect,
                                         [](b::ToolCallRequest req) {
                                             int sum = req.arguments["a"].get<int>() +
                                                       req.arguments["b"].get<int>();
                                             b::ToolCallResult r;
                                             r.result.value.call_id.assign(req.call_id);
                                             r.result.value.name.assign(req.tool_name);
                                             r.result.value.content.assign(std::to_string(sum));
                                             r.result.value.ok = true;
                                             r.result.value.status.assign("ok");
                                             r.provider_id.assign("native.math");
                                             return b::ToolCallOutcome{transfer::move(r)};
                                         }});
            return opts;
        },
        "openai_completion");

    CHECK(server.finish() == 4);
    CHECK(out.outbox.size() == 1 && out.outbox[0].text == "Answer is 42 and pong:hello.");
    CHECK(out.settlements.size() == 1 && out.settlements[0].kind == n::ExitKind::completed);
    auto restored = b::read_cold_restore(dir, descriptors("openai_completion"));
    CHECK(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
          restored.memory->records->index().keys.size() == 1);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// Each fixture describes the operation under test. Adapt synchronous
// samples to the production reply protocol here, including all refusal paths.
template <class Sample> class FixtureFacet final {
    Sample sample_;

  public:
    template <class... Inputs>
    explicit FixtureFacet(Inputs... inputs) : sample_(n::transfer::move(inputs)...) {}
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept {
        return sample_.describe();
    }
    void start_bindings(b::ToolBindingWork work,
                        b::FacetReplyOwner<b::ToolBindingOutcome> reply) noexcept {
        if constexpr (requires { &Sample::bindings; })
            reply->finish(sample_.bindings(n::transfer::move(work)));
        else
            reply->finish(std::string("tool generation changes unavailable"));
    }
    void start_deadline(std::uint64_t generation, n::channel::TaskDestinations routes,
                        b::DeadlineReplyOwner reply) noexcept {
        if constexpr (requires { &Sample::service_deadline; })
            reply->finish(sample_.service_deadline(generation, n::transfer::move(routes)));
        else
            reply->finish(0);
    }
    void start_control(std::uint64_t generation, std::string wire,
                       b::ControlReplyOwner reply) noexcept {
        if constexpr (requires { &Sample::control; })
            reply->finish(sample_.control(generation, n::transfer::move(wire)));
        else
            reply->finish({});
    }
    void start(b::ToolFacetInvokeRequest input, b::ToolReplyOwner reply) noexcept {
        if constexpr (requires { &Sample::start; })
            sample_.start(n::transfer::move(input), n::transfer::move(reply));
        else
            reply->finish(sample_.invoke(n::transfer::move(input)));
    }
    bool lifecycle(b::ToolFacetLifecycleKind kind, std::string turn,
                   std::optional<n::channel::UserRoute> route,
                   n::channel::TaskDestinations dest) noexcept {
        return sample_.lifecycle(kind, n::transfer::move(turn), n::transfer::move(route),
                                 n::transfer::move(dest));
    }
    bool asynchronous_delivery() const noexcept {
        if constexpr (requires { &Sample::asynchronous_delivery; })
            return sample_.asynchronous_delivery();
        else
            return false;
    }
    void start_delivery(std::string token, b::ToolFacetDeliveryAction action,
                        b::FacetReplyOwner<int> reply) noexcept {
        if constexpr (requires { &Sample::start_delivery; })
            sample_.start_delivery(n::transfer::move(token), action, n::transfer::move(reply));
        else
            reply->finish(-1);
    }
    bool settle_delivery(std::string token, b::ToolFacetDeliveryAction action) noexcept {
        return sample_.settle_delivery(n::transfer::move(token), action);
    }
};
template <class Sample, class... Args> auto facet_sample(Args... args) {
    return n::port::make<b::ToolFacet, FixtureFacet<Sample>>(n::transfer::move(args)...);
}

// A facet whose tool declares context beside its result: the host hands the bodies on, untouched.
class ContextFacet final {
  public:
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept {
        b::ToolFacetManifest m;
        m.generation = 1;
        m.dispatch.generation = 1;
        m.catalog.generation = 1;
        m.catalog.domains.assign("[]");
        ir::ToolDefinition def{"facet_manual", "Loads a manual", {{"type", "object"}}};
        m.provider_tools.push_back(def);
        m.surface.rows.push_back({"facet_manual", "sig-manual", "facet_manual"});
        m.dispatch.bindings.push_back({"plugin:facet.manual", std::string(ex::singleton), 1});
        m.dispatch.aliases.push_back(
            {"facet_manual", "plugin:facet.manual", ex::Mode::direct, true, 1});
        m.catalog.rows.push_back({"facet_manual",
                                  "facet_manual",
                                  "io",
                                  "",
                                  "",
                                  "python",
                                  {},
                                  R"({"alias":"facet_manual"})",
                                  "sig-manual",
                                  R"({"alias":"facet_manual"})"});
        return m;
    }
    b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest) noexcept {
        b::ToolFacetInvokeReply rep;
        rep.transport_ok = true;
        rep.ok = true;
        rep.status.assign("ok");
        rep.content.assign("loaded; its manual follows in conversation context");
        rep.provider_id.assign("python.skill");
        rep.contexts.push_back({"MANUAL-BODY-7f3a: run the deploy checks.",
                                "skill_manual",
                                R"({"skill_id":"deploy-checks"})",
                                {"artifact-1"}});
        rep.contexts.push_back({"a second body", "skill_manual", "{}", {}});
        return rep;
    }
    bool lifecycle(b::ToolFacetLifecycleKind kind, std::string turn,
                   std::optional<n::channel::UserRoute> route,
                   n::channel::TaskDestinations) noexcept {
        if (kind == b::ToolFacetLifecycleKind::begin_turn && turn == "ctx") {
            return route && route->endpoint == "origin" && route->channel == "socket" &&
                   route->scope == "exact" && route->reply_target == R"({"request_id":"one"})";
        }
        return !route;
    }
    bool settle_delivery(std::string, b::ToolFacetDeliveryAction) noexcept {
        return true;
    }
};

using Host = std::unique_ptr<b::NativeToolExecutionHost>;
struct DirectCall {
    std::vector<std::uint64_t> drained;
    void retire(std::uint64_t generation) {
        drained.push_back(generation);
    }
    Host host;
    std::optional<b::ToolCallResult> held;
    bool joined{};
    n::LoopCommands<DirectCall> callbacks_{lease::access::make_rw(*this)};
    template <auto Method, class... T> auto bind(T... values) const {
        return
            [port = callbacks_.port(), ... bound = transfer::move(values)](auto... args) noexcept {
                return port->template call<Method>(bound..., transfer::move(args)...);
            };
    }

    explicit DirectCall(Host value) : host(transfer::move(value)) {}
    void capture(b::ToolCallOutcome outcome) {
        CHECK(!held);
        held.emplace(
            take<b::ToolCallResult>(transfer::move(outcome), std::source_location::current()));
    }
    void close() {
        CHECK(!joined);
        joined = true;
        host.reset();
    }
};
void test_tool_declared_context_follows_the_batch(std::string lib_dir) {
    {
        // The host alone: what the facet declared reaches the invocation's outcome, whole and in order.
        uv_loop_t loop;
        CHECK(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        lease::access::make_rw(options.facet).assign(facet_sample<ContextFacet>());
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, transfer::move(options)),
            std::source_location::current());
        DirectCall probe{transfer::move(host)};
        CHECK((!probe.host->begin_turn("ctx", {}, {})));
        CHECK((probe.host->begin_turn(
            "ctx",
            n::channel::UserRoute{"origin", "socket", R"({"request_id":"one"})", "exact", {}},
            {})));
        CHECK((probe.host->submit_call(
                   {"ctx", "ctx-call", "facet_manual", ir::Json::object(), 0, {0, 1, 0}, true},
                   probe.bind<&DirectCall::capture>()) == n::Enqueue::queued));
        probe.host->quiesce(probe.bind<&DirectCall::close>());
        uv_run(&loop, UV_RUN_DEFAULT);
        CHECK(probe.joined && !probe.host && probe.held.has_value() &&
              probe.held->contexts.size() == 2);
        CHECK(probe.held->contexts[0].content == "MANUAL-BODY-7f3a: run the deploy checks." &&
              probe.held->contexts[0].semantic_kind == "skill_manual");
        CHECK(probe.held->contexts[0].metadata_payload == R"({"skill_id":"deploy-checks"})" &&
              probe.held->contexts[0].artifacts.size() == 1 &&
              probe.held->contexts[0].artifacts[0] == "artifact-1");
        CHECK(probe.held->contexts[1].content == "a second body" &&
              probe.held->contexts[1].artifacts.empty());
        CHECK(uv_loop_close(&loop) == 0);
    }

    // The whole turn: two calls in one batch, the first declaring context, the second none.
    auto dir = make_temp_dir("tool-context");
    LoopbackModelServer server([](unsigned round, std::string body) {
        if (round == 1)
            return completion_calls("cmpl-1",
                                    {{"c1", "native_manual", R"({"name":"deploy-checks"})"},
                                     {"c2", "native_ping", R"({"msg":"hello"})"}});
        if (round == 2) {
            CHECK(body.find("fixture-background-id") == std::string::npos);
            // On the user's side, after every result of its batch, before anything the model says next.
            auto parsed = ir::parse_json(body);
            CHECK(std::holds_alternative<ir::Json>(parsed));
            auto messages = std::get<ir::Json>(parsed)["messages"];
            CHECK(messages.is_array() && messages.size() >= 5);
            auto context = messages[messages.size() - 1];
            // The wire carries a user message's content as typed parts, or as one string.
            std::string shown;
            if (context["content"].is_string())
                shown.assign(context["content"].get<std::string>());
            else
                for (auto part : context["content"])
                    shown += part["text"].get<std::string>();
            CHECK(context["role"] == "user" &&
                  shown.find("MANUAL-BODY-7f3a") != std::string::npos &&
                  messages[messages.size() - 2]["role"] == "tool" &&
                  messages[messages.size() - 3]["role"] == "tool" &&
                  messages[messages.size() - 4]["role"] == "assistant");
            return completion_text("cmpl-2", "Manual read.");
        }
        return completion_text("cmpl-late", "");
    });

    auto out = run_with_host(
        lib_dir, dir, server.url(),
        []() {
            b::NativeToolHostOptions opts;
            ir::ToolDefinition manual_def{
                "native_manual",
                "Load a manual",
                {{"type", "object"}, {"properties", {{"name", {{"type", "string"}}}}}}};
            opts.native_tools.push_back(
                {b::ToolSchedule::serial,
                 transfer::move(manual_def),
                 "native:skill.manual",
                 "skill",
                 "Load a manual",
                 {"skill"},
                 ex::Mode::direct,
                 [](b::ToolCallRequest req) {
                     b::ToolCallResult r;
                     r.result.value.call_id.assign(req.call_id);
                     r.result.value.name.assign(req.tool_name);
                     r.result.value.content.assign(
                         "loaded; its manual follows in conversation context");
                     r.result.value.ok = true;
                     r.result.value.status.assign("ok");
                     r.provider_id.assign("native.skill");
                     r.contexts.push_back({"MANUAL-BODY-7f3a: run the deploy checks.",
                                           "skill_manual",
                                           R"({"skill_id":"deploy-checks"})",
                                           {},
                                           "fixture-background-id"});
                     return b::ToolCallOutcome{transfer::move(r)};
                 }});
            ir::ToolDefinition ping_def{
                "native_ping",
                "Ping directly",
                {{"type", "object"}, {"properties", {{"msg", {{"type", "string"}}}}}}};
            opts.native_tools.push_back({b::ToolSchedule::serial,
                                         transfer::move(ping_def),
                                         "native:net.ping",
                                         "net",
                                         "Direct ping",
                                         {"net"},
                                         ex::Mode::direct,
                                         [](b::ToolCallRequest req) {
                                             b::ToolCallResult r;
                                             r.result.value.call_id.assign(req.call_id);
                                             r.result.value.name.assign(req.tool_name);
                                             r.result.value.content.assign(
                                                 "pong:" + req.arguments["msg"].get<std::string>());
                                             r.result.value.ok = true;
                                             r.result.value.status.assign("ok");
                                             r.provider_id.assign("native.ping");
                                             return b::ToolCallOutcome{transfer::move(r)};
                                         }});
            return opts;
        },
        "openai_completion");

    CHECK(server.finish() == 2);
    // A result read before producer publication leaves a consumed placeholder.
    sqlite3* inbox{};
    CHECK((sqlite3_open_v2((dir + "/data/background-inbox.sqlite3").c_str(), &inbox,
                           SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK));
    sqlite3_stmt* receipt{};
    CHECK((
        sqlite3_prepare_v2(
            inbox,
            "SELECT consumed FROM results WHERE workflow_id='fixture-background-id' AND payload='{}'",
            -1, &receipt, nullptr) == SQLITE_OK));
    CHECK((sqlite3_step(receipt) == SQLITE_ROW && sqlite3_column_int(receipt, 0) == 1));
    CHECK(sqlite3_finalize(receipt) == SQLITE_OK && sqlite3_close(inbox) == SQLITE_OK);
    CHECK(out.outbox.size() == 1 && out.outbox[0].text == "Manual read.");
    CHECK(out.settlements.size() == 1 && out.settlements[0].kind == n::ExitKind::completed);
    // It is in the record: one message for the one body, the accepted call its source, the tool's own metadata kept.
    auto restored = b::read_cold_restore(dir, descriptors("openai_completion"));
    CHECK(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
          restored.memory->records->index().keys.size() == 1);
    auto const id = restored.memory->records->index().keys[0].id;
    auto key = restored.memory->records->lookup(id);
    CHECK(key.outcome.code == h::TableCode::ok);
    auto series = restored.memory->records->read_messages(id, key.token);
    auto* messages = std::get_if<h::MessageSeries>(&series);
    CHECK(messages != nullptr);
    ir::Message const* context = nullptr;
    std::size_t contexts = 0, results = 0;
    auto view = **messages;
    for (auto it = view.begin(); it != view.end(); ++it) {
        auto const* message = *it;
        if (message->message_id.rfind("tool-context:", 0) == 0) {
            ++contexts;
            context = message;
        }
        for (auto part : message->parts)
            if (std::holds_alternative<ir::ToolResult>(part))
                ++results;
    }
    CHECK(contexts == 1 && results == 2 && context);
    CHECK(context->role == ir::Role::user && context->semantic_kind == "skill_manual");
    CHECK(context->message_id == "tool-context:c1:0");
    auto* text = std::get_if<ir::Text>(&context->parts[0]);
    CHECK(text && text->text == "MANUAL-BODY-7f3a: run the deploy checks." &&
          context->parts.size() == 1);
    CHECK(context->metadata.is_object() && context->metadata["skill_id"] == "deploy-checks" &&
          !context->metadata.contains("source_tool_call_id"));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

struct Events {
    std::array<n::detail::Notification, 6> seen;
    void record() noexcept {
        for (auto i = seen.begin(); i != seen.end(); ++i)
            if (i->try_notify())
                return;
        std::abort();
    }
    int count() const noexcept {
        int total = 0;
        for (auto i = seen.begin(); i != seen.end(); ++i)
            total += int(i->sent());
        return total;
    }
};
struct Stats {
    n::detail::Notification ran_off_loop, changed_worker;
    Events committed, acked, began, sealed, ended, aborted, destroyed, invocations;
    bool transport_ok = true, commit_ok = true, abort_ok = true, deferred = false;
    std::optional<uv_thread_t> worker_thread;
    bool same_worker(uv_thread_t thread) const noexcept {
        return worker_thread && uv_thread_equal(&*worker_thread, &thread);
    }
    b::ToolReplyOwner pending;
};
using StatsGrant = lease::access::exclusive_access<Stats, lease::access::shared>;
class MockFacet final {
    uv_thread_t loop_thread_ = uv_thread_self();
    StatsGrant stats_;
    bool deferred_;

  public:
    explicit MockFacet(StatsGrant stats)
        : stats_(transfer::move(stats)), deferred_(stats_->deferred) {}
    ~MockFacet() {
        auto current = uv_thread_self();
        CHECK((uv_thread_equal(&current, &loop_thread_)));
        stats_->destroyed.record();
    }
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept {
        b::ToolFacetManifest m;
        m.generation = 1;
        m.dispatch.generation = 1;
        m.catalog.generation = 1;
        m.catalog.domains.assign("[]");
        ir::ToolDefinition def{"big_facet", "Returns large text", {{"type", "object"}}};
        m.provider_tools.push_back(def);
        m.success_hints.try_emplace("big_facet", decltype(m.success_hints)::mapped_type{
                                                     {"absent", "Not mounted."},
                                                     {"inspect", "Inspect the retained data."}});
        m.dispatch.bindings.push_back({"plugin:inspect", std::string(ex::singleton), 2});
        m.dispatch.aliases.push_back({"inspect", "plugin:inspect", ex::Mode::indirect, false, 2});
        m.surface.rows.push_back({"inspect", "sig-inspect", ""});
        m.catalog.rows.push_back(
            {"inspect",
             "inspect",
             "io",
             "",
             "",
             "python",
             {},
             R"({"alias":"inspect"})",
             "",
             R"({"alias":"inspect","input_schema":{"properties":{"limit":{"type":"integer","default":7},"path":{"type":"string"}},"required":["path"]}})"});
        m.surface.rows.push_back({"big_facet", "sig-big", "big_facet"});
        m.dispatch.bindings.push_back({"plugin:big.read", std::string(ex::singleton), 1});
        m.dispatch.aliases.push_back({"big_facet", "plugin:big.read", ex::Mode::direct, true, 1});
        m.catalog.rows.push_back({"big_facet",
                                  "big_facet",
                                  "io",
                                  "",
                                  "",
                                  "python",
                                  {},
                                  R"({"alias":"big_facet"})",
                                  "sig-big",
                                  R"({"alias":"big_facet"})"});
        return m;
    }
    void start(b::ToolFacetInvokeRequest req, b::ToolReplyOwner reply) noexcept {
        if (req.call_id == "delayed") {
            CHECK(!stats_->pending);
            lease::access::make_rw(stats_->pending).assign(transfer::move(reply));
            return;
        }
        if (req.call_id == "inline-twice") {
            req.call_id.assign("no-delivery");
            reply->finish(invoke(transfer::move(req)));
            reply->finish({});
            return;
        }
        reply->finish(invoke(n::transfer::move(req)));
    }
    b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest req) noexcept {
        if (req.call_id == "cf1")
            CHECK(req.arguments_json == R"({"msg":"中文"})");

        auto current = uv_thread_self();
        if (!uv_thread_equal(&current, &loop_thread_))
            stats_->ran_off_loop.notify();
        if (!stats_->worker_thread)
            stats_->worker_thread.emplace(current);
        else if (!stats_->same_worker(current))
            stats_->changed_worker.notify();
        stats_->invocations.record();
        b::ToolFacetInvokeReply rep;
        rep.transport_ok = stats_->transport_ok;
        rep.ok = true;
        rep.status.assign("ok");
        rep.content.assign("HEAD-" + std::string(400, 'X') + "-TAIL");
        rep.provider_id.assign("mock.facet");
        if (req.call_id == "cf1")
            rep.model_metadata_json.assign(R"({"details":{"page":1}})");
        if (req.call_id == "cf-fail") {
            rep.ok = false;
            rep.status.assign("error");
            rep.receipt.emplace(b::InvocationReceipt{b::InvocationKind::failed, ir::Effect::unknown,
                                                     ex::Retry::reconcile_first});
            rep.model_metadata_json.assign(
                R"({"code":"transport","error":"The response was lost.","details":{"field":"workspace_root"},"recovery":"Inspect the workspace before retrying."})");
        } else if (req.call_id == "cf-hint") {
            rep.model_metadata_json.assign(
                R"({"affordances":[{"tool":"big_facet","arguments":{},"reason":"Read the next page."}]})");
        } else if (req.call_id != "no-delivery")
            rep.delivery_token.emplace("tok-" + req.call_id);
        return rep;
    }
    bool lifecycle(b::ToolFacetLifecycleKind kind, std::string,
                   std::optional<n::channel::UserRoute>, n::channel::TaskDestinations) noexcept {
        if (kind == b::ToolFacetLifecycleKind::begin_turn)
            stats_->began.record();
        else if (kind == b::ToolFacetLifecycleKind::seal_batch)
            stats_->sealed.record();
        else if (kind == b::ToolFacetLifecycleKind::end_turn)
            stats_->ended.record();
        return true;
    }
    bool asynchronous_delivery() const noexcept {
        return deferred_;
    }
    void start_delivery(std::string token, b::ToolFacetDeliveryAction action,
                        b::FacetReplyOwner<int> done) noexcept {
        auto current = uv_thread_self();
        CHECK((stats_->same_worker(current)));
        CHECK(!stats_->destroyed.count());
        done->finish(settle_delivery(transfer::move(token), action) ? 0 : 1);
    }
    bool settle_delivery(std::string, b::ToolFacetDeliveryAction action) noexcept {
        if (action == b::ToolFacetDeliveryAction::commit) {
            stats_->committed.record();
            return stats_->commit_ok;
        } else if (action == b::ToolFacetDeliveryAction::acknowledge)
            stats_->acked.record();
        else if (action == b::ToolFacetDeliveryAction::abort) {
            stats_->aborted.record();
            return stats_->abort_ok;
        }
        return true;
    }
};

struct DeliveryRun {
    uv_loop_t loop{};
    Stats facts;
    Host host;
    std::optional<b::ToolCallResult> held;
    unsigned calls{}, denied{};
    bool joined{}, barrier{}, committed{}, acknowledged{}, received{};
    n::LoopCommands<DeliveryRun> callbacks_{lease::access::make_rw(*this)};
    template <auto Method, class... T> auto bind(T... values) const {
        return
            [port = callbacks_.port(), ... bound = transfer::move(values)](auto... args) noexcept {
                return port->template call<Method>(bound..., transfer::move(args)...);
            };
    }

    void start(std::string root, std::size_t budget) {
        CHECK(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        lease::access::make_rw(options.facet)
            .assign(facet_sample<MockFacet>(lease::access::make_rw<lease::access::shared>(facts)));
        if (budget)
            options.max_inline_chars = budget;
        if (!root.empty())
            options.snapshot_root.assign(transfer::move(root));
        lease::access::make_rw(host).assign(
            take<Host>(b::NativeToolExecutionHost::create(&loop, transfer::move(options)),
                       std::source_location::current()));
    }
    void run() {
        uv_run(&loop, UV_RUN_DEFAULT);
    }
    void end() {
        host.reset();
        CHECK(uv_loop_close(&loop) == 0);
    }
    void mark_joined() {
        CHECK(!joined && facts.destroyed.count() == 1);
        joined = true;
    }
    void close() {
        mark_joined();
        host.reset();
    }
    void capture(b::ToolCallOutcome outcome) {
        CHECK(!held);
        held.emplace(
            take<b::ToolCallResult>(transfer::move(outcome), std::source_location::current()));
    }
    void after_reuse(unsigned index, b::ToolCallOutcome result) {
        auto value =
            take<b::ToolCallResult>(transfer::move(result), std::source_location::current());
        auto refs = value.result.value.snapshot_refs;
        if (index < 3) {
            CHECK(refs.empty() && value.result.value.ok &&
                  value.result.value.content.find("snapshot unavailable") != std::string::npos);
            CHECK(value.commit_delivery() && value.acknowledge());
        } else {
            CHECK(refs.size() == 1 &&
                  refs.front().origin_call_id == "reuse-" + std::to_string(index));
            auto path = refs.front().path;
            CHECK((::access(path.c_str(), F_OK) == 0));
            if (index == 4) {
                CHECK(::unlink(path.c_str()) == 0);
                CHECK(!value.commit_delivery());
            }
            if (index == 5) {
                CHECK(value.commit_delivery() && value.acknowledge());
                CHECK((!value.abort_delivery() && ::access(path.c_str(), F_OK) == 0));
            } else {
                CHECK(value.abort_delivery());
                CHECK((::access(path.c_str(), F_OK) != 0 && errno == ENOENT));
            }
        }

        ++calls;
    }
    void reuse(std::string dir) {
        auto path = dir + "/not-a-directory";
        int occupied = n::posix::open_file(path.c_str(), O_CREAT | O_WRONLY | O_EXCL, 0600);
        CHECK(occupied >= 0 && ::close(occupied) == 0);
        start(path, 128);
        for (unsigned index = 0; index < 6; ++index) {
            if (index == 3)
                CHECK(::unlink(path.c_str()) == 0);
            CHECK(
                (host->submit_call({"reuse",
                                    "reuse-" + std::to_string(index),
                                    "big_facet",
                                    ir::Json::object(),
                                    index,
                                    {0, 1, 0},
                                    true},
                                   bind<&DeliveryRun::after_reuse>(index)) == n::Enqueue::queued));
            run();
            CHECK(calls == index + 1);
        }
        host->quiesce(bind<&DeliveryRun::mark_joined>());
        CHECK(joined && facts.destroyed.count() == 1);
        CHECK(facts.committed.count() == 4 && facts.acked.count() == 4 &&
              facts.aborted.count() == 2);
        CHECK(facts.invocations.count() == 6 && !facts.changed_worker.sent() &&
              facts.ran_off_loop.sent());
        end();
    }
    void report_late(bool drop, b::ToolCallOutcome value) {
        CHECK(barrier && !joined && calls == 0);
        ++calls;
        if (drop) {
            auto fault = take<n::Fault>(transfer::move(value), std::source_location::current());
            CHECK(fault.kind == n::FaultKind::transport && fault.extent == n::Extent::uncertain);
            CHECK(fault.diagnostic == "tool completion missing or malformed");
        } else {
            auto out =
                take<b::ToolCallResult>(transfer::move(value), std::source_location::current());
            CHECK(out.result.value.ok && out.result.value.content == "late");
        }
    }
    void inline_result(b::ToolCallOutcome value) {
        CHECK(!barrier && !joined &&
              take<b::ToolCallResult>(transfer::move(value), std::source_location::current())
                  .result.value.ok);
        barrier = true;
    }
    void after_late() {
        CHECK(calls == 1);
        mark_joined();
    }
    void delayed(bool drop) {
        start({}, 0);
        CHECK((host->submit_call(
                   {"reply", "delayed", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                   bind<&DeliveryRun::report_late>(drop)) == n::Enqueue::queued));
        CHECK((host->submit_call(
                   {"reply", "inline-twice", "big_facet", ir::Json::object(), 1, {0, 1, 0}, true},
                   bind<&DeliveryRun::inline_result>()) == n::Enqueue::queued));
        // One physical worker. The second reply hands off the first submission's retained port.
        while (!barrier)
            CHECK((uv_run(&loop, UV_RUN_ONCE) != 0));
        CHECK(facts.pending && calls == 0);
        host->quiesce(bind<&DeliveryRun::after_late>());
        CHECK(!joined && facts.destroyed.count() == 0);
        if (!drop) {
            b::ToolFacetInvokeReply value;
            value.transport_ok = true;
            value.ok = true;
            value.status.assign("ok");
            value.content.assign("late");
            facts.pending->finish(transfer::move(value));
        } else
            facts.pending.reset();
        uv_run(&loop, UV_RUN_DEFAULT);
        CHECK(calls == 1 && joined);
        // A spent port may outlive the job. Never touch its retired mailbox.
        if (!drop) {
            facts.pending->finish({});
            facts.pending.reset();
        }

        end();
    }
    void failed(int mode, b::ToolCallOutcome value) {
        ++calls;
        auto failure = take<n::Fault>(transfer::move(value), std::source_location::current());
        CHECK(failure.kind == n::FaultKind::transport);
        if (mode == 3)
            CHECK(failure.diagnostic.find("delivery abort failed") != std::string::npos);
    }
    void after_retire() {
        CHECK(calls == 1);
        close();
    }
    void retire(bool deferred, int mode) {
        facts.deferred = deferred;
        facts.transport_ok = mode < 2;
        facts.abort_ok = mode != 3;
        start({}, 0);
        std::function<void(b::ToolCallOutcome)> done;
        if (mode != 1)
            lease::access::make_rw(done).assign(bind<&DeliveryRun::failed>(mode));
        CHECK((
            host->submit_call(
                {"retirement", "retired-call", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                transfer::move(done)) == n::Enqueue::queued));
        if (mode == 0)
            host.reset();
        if (mode == 4) {
            host->quiesce(bind<&DeliveryRun::after_retire>());
            CHECK(!joined);
            CHECK((host->submit_call(
                       {"late", "late-call", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                       {}) == n::Enqueue::closed));
        }
        run();
        CHECK(joined == (mode == 4));
        CHECK(calls == (mode >= 2 ? 1u : 0u));
        CHECK(facts.aborted.count() == 1 && !facts.committed.count() && !facts.acked.count());
        host.reset();
        CHECK(facts.destroyed.count() == 1);
        end();
    }
    // A plain result may outlive the host. Quiesce from inside finish.
    void after_plain(b::ToolCallOutcome result) {
        capture(transfer::move(result));
        CHECK(!held->commit_delivery && !held->abort_delivery && !held->acknowledge);
        host->quiesce(bind<&DeliveryRun::close>());
        CHECK(!joined && !facts.destroyed.count());
    }
    void plain() {
        start({}, 0);
        CHECK((host->submit_call(
                   {"plain", "no-delivery", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                   bind<&DeliveryRun::after_plain>()) == n::Enqueue::queued));
        run();
        CHECK(joined && !host && held && held->result.value.ok);
        held.reset();
        CHECK(facts.invocations.count() == 1 && !facts.acked.count() && !facts.aborted.count());
        end();
    }
    void reject(bool ok) {
        CHECK(!ok);
        ++denied;
    }
    void commit(bool accepted, bool ok) {
        CHECK(!committed && ok == accepted);
        committed = true;
    }
    void receive_terminal(bool ok) {
        CHECK(!joined && !facts.destroyed.count() && !acknowledged && ok);
        acknowledged = ok;
    }
    void retained(bool deferred, bool accepted) {
        facts.commit_ok = accepted;
        facts.deferred = deferred;
        start({}, 0);
        CHECK(
            (host->submit_call(
                 {"retained", "retained-call", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                 bind<&DeliveryRun::capture>()) == n::Enqueue::queued));
        host->quiesce(bind<&DeliveryRun::close>());
        run();
        CHECK(held && !joined && !facts.destroyed.count());
        using Action = b::ToolFacetDeliveryAction;
        if (deferred) {
            auto dispatch = held->physical_delivery;
            held.reset();
            auto deny = bind<&DeliveryRun::reject>();
            dispatch(Action::acknowledge, deny);
            dispatch(Action::commit, bind<&DeliveryRun::commit>(accepted));
            dispatch(Action::commit, deny);
            dispatch(Action::abort, deny);
            dispatch(Action::acknowledge, deny);
            CHECK(denied == 4);
            run();
            CHECK(committed && !joined);
            {
                auto last = dispatch;
                lease::access::make_rw(dispatch).assign(b::PhysicalDelivery{});
                host.reset();
                last(Action::commit, deny);
                last(accepted ? Action::abort : Action::acknowledge, deny);
                auto terminal = accepted ? Action::acknowledge : Action::abort;
                last(terminal, bind<&DeliveryRun::receive_terminal>());
                last(terminal, deny);
                CHECK(denied == 7);
            }
            CHECK(!joined && !facts.destroyed.count());
            run();
            CHECK(acknowledged);
        } else {
            CHECK(!held->acknowledge());
            CHECK(held->commit_delivery() == accepted);
            CHECK(!held->commit_delivery());
            CHECK(!(accepted ? held->abort_delivery : held->acknowledge)());
            auto acknowledge = accepted ? held->acknowledge : held->abort_delivery;
            held.reset();
            CHECK(!joined);
            CHECK(acknowledge() && !acknowledge());
        }
        CHECK(facts.committed.count() == 1 && facts.acked.count() == int(accepted));
        CHECK(joined && facts.destroyed.count() == 1 && facts.aborted.count() == int(!accepted));
        end();
    }
    void after_drop() {
        CHECK(facts.aborted.count() == int(!facts.commit_ok) &&
              facts.acked.count() == int(facts.commit_ok));
        close();
    }
    void after_copy(bool expected, bool ok) {
        CHECK(!received && expected == ok && !joined);
        received = true;
    }
    void dropped(std::string dir, bool deferred, std::optional<bool> decision) {
        facts.deferred = deferred;
        facts.commit_ok = decision.value_or(false);
        start(dir + "/drop", 128);
        CHECK((host->submit_call(
                   {"drop", "dropped", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                   bind<&DeliveryRun::capture>()) == n::Enqueue::queued));
        run();
        CHECK(held && held->result.value.snapshot_refs.size() == 1);
        auto path = held->result.value.snapshot_refs.front().path;
        host->quiesce(bind<&DeliveryRun::after_drop>());
        {
            auto copy = *held;
            held.reset();
            CHECK((!joined && ::access(path.c_str(), F_OK) == 0 && !facts.aborted.count()));
            if (decision)
                copy.settle(b::ToolFacetDeliveryAction::commit,
                            bind<&DeliveryRun::after_copy>(*decision));
        }
        if (deferred)
            CHECK(!joined);
        run();
        CHECK(joined && received == decision.has_value() &&
              facts.committed.count() == int(decision.has_value()));
        CHECK(((::access(path.c_str(), F_OK) == 0) == facts.commit_ok));
        end();
    }
};

void test_async_facet_worker_delivery_and_truncation(std::string lib_dir) {
    auto dir = make_temp_dir("async-facet");
    Stats stats;
    LoopbackModelServer server([](unsigned round, std::string body) {
        if (round == 1)
            return completion_calls("f1", {{"cf1", "big_facet", R"({"msg":"中文"})"},
                                           {"cf2", "ghost_tool", "{}"},
                                           {"cf-fail", "big_facet", "{}"},
                                           {"cf-hint", "big_facet", "{\"page\":2}"}});
        CHECK(body.find("workspace_root") != std::string::npos &&
              body.find("reconcile_first") != std::string::npos &&
              body.find("Inspect the workspace before retrying.") != std::string::npos &&
              body.find("Read the next page.") != std::string::npos);
        auto advice = body.find("Inspect the workspace before retrying.");
        CHECK((advice != std::string::npos && body.find("Inspect the workspace before retrying.",
                                                        advice + 1) == std::string::npos));
        CHECK(body.find("The response was lost.") < advice);
        auto wire = ir::Json::parse(body, nullptr, false);
        CHECK(wire.is_object() && wire.contains("messages"));
        unsigned hints = 0;
        for (auto message : wire["messages"]) {
            if (message.value("role", "") != "tool")
                continue;
            auto parts = message["content"];
            CHECK(parts.is_array() && parts.size() == 1 && parts[0]["text"].is_string());
            auto content = parts[0]["text"].get<std::string>();
            constexpr std::string_view marker = "\n\nTool result metadata: ";
            auto pos = content.find(marker);
            if (pos == std::string::npos)
                continue;
            CHECK((content.find(marker, pos + 1) == std::string::npos));
            auto meta = ir::Json::parse(content.substr(pos + marker.size()), nullptr, false);
            CHECK(meta.is_object());
            if (meta.contains("next_tool_hints")) {
                ++hints;
                CHECK(message["tool_call_id"] == "cf1" && meta["details"]["page"] == 1 &&
                      meta["next_tool_hints"][0]["name"] == "inspect");
                CHECK(meta["next_tool_hints"].size() == 1);
                CHECK(
                    (meta["next_tool_hints"][0]["signature"] ==
                     R"hint(call_tool(name="inspect", args={path: string, limit?: integer}))hint"));
                CHECK((content.substr(0, pos).find("[truncated by native execution]") !=
                       std::string::npos));
            }
        }
        CHECK(hints == 1);
        CHECK(body.find("HEAD-") != std::string::npos && body.find("-TAIL") != std::string::npos &&
              body.find("[truncated by native execution]") != std::string::npos);
        CHECK(body.find("unknown_tool") != std::string::npos);
        return completion_text("f2", "Handled facet and unknown tool.");
    });

    auto out = run_with_host(lib_dir, dir, server.url(),
                             n::ff_static::bind_once(
                                 [](StatsGrant grant) {
                                     b::NativeToolHostOptions opts;
                                     lease::access::make_rw(opts.facet)
                                         .assign(facet_sample<MockFacet>(transfer::move(grant)));
                                     opts.max_inline_chars = 128;
                                     return opts;
                                 },
                                 lease::access::make_rw<lease::access::shared>(stats)),
                             "openai_completion");
    CHECK(server.finish() == 2);
    CHECK(stats.ran_off_loop.sent());
    CHECK(stats.committed.count() == 1 && stats.acked.count() == 1);
    CHECK(stats.began.count() == 1 && stats.sealed.count() == 1 && stats.ended.count() == 1);
    CHECK(out.outbox.size() == 1 && out.outbox[0].text == "Handled facet and unknown tool.");

    DeliveryRun{}.reuse(dir);
    for (bool drop : {false, true})
        DeliveryRun{}.delayed(drop);
    for (bool deferred : {false, true}) {
        for (int mode = 0; mode < 5; ++mode)
            DeliveryRun{}.retire(deferred, mode);
        for (bool accepted : {false, true})
            DeliveryRun{}.retained(deferred, accepted);
        for (auto commit :
             {std::optional<bool>{}, std::optional<bool>{false}, std::optional<bool>{true}})
            DeliveryRun{}.dropped(dir, deferred, commit);
    }
    DeliveryRun{}.plain();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_snapshot_spill_and_native_read_result_snapshot(std::string lib_dir) {
    auto dir = make_temp_dir("snapshot-spill");
    auto snap_dir = (std::filesystem::path(dir) / "data/result-snapshots").string();
    const std::string payload =
        "中😀" + std::string(199, 'A') + "-SECRET_MIDDLE_TOKEN-" + std::string(200, 'Z') + "-END";
    struct SnapshotModel {
        std::string captured_id;

        std::string operator()(unsigned round, std::string body) {
            if (round == 1) {
                auto parsed = ir::parse_json(body);
                CHECK(std::holds_alternative<ir::Json>(parsed));
                auto tools = std::get<ir::Json>(parsed)["tools"];
                CHECK(tools.is_array() && tools.size() == 2); // big_dump + read_result_snapshot
                return completion_calls("sp-1", {{"cs1", "big_dump", "{}"}});
            }
            if (round == 2) {
                auto wire = ir::Json::parse(body, nullptr, false);
                CHECK(wire.is_object() && wire.contains("messages"));
                auto receipt = wire["messages"].back()["content"][0]["text"];
                CHECK(receipt.is_string());
                auto text = receipt.get<std::string>();
                CHECK(text.starts_with("中😀"));
                CHECK(text.find("\n[spilled snapshot_id=") ==
                      180 - 2 + std::string_view("中😀").size());
                CHECK(text.find("call read_result_snapshot to inspect]") != std::string::npos);
                auto key = body.find("snapshot_id=\\\"");
                CHECK(key != std::string::npos);
                key += 14;
                auto end = body.find("\\\"", key);
                CHECK(end != std::string::npos);
                captured_id.assign(body.substr(key, end - key));
                CHECK(captured_id.size() == 32 &&
                      captured_id.find_first_not_of("0123456789abcdef") == std::string::npos);
                CHECK(body.find("snapshot_refs") == std::string::npos);
                CHECK(body.find("SECRET_MIDDLE_TOKEN") ==
                      std::string::npos); // middle was spilled, not inline!
                return completion_calls(
                    "sp-2",
                    {{"cs2", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id + R"(","offset":195,"limit":40})"},
                     {"cs3", "read_result_snapshot", R"({"snapshot_id":"../etc/passwd"})"},
                     {"cs4", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id + R"(","offset":-1})"},
                     {"cs5", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id + R"(","limit":0})"},
                     {"cs6", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id + R"(","offset":"1"})"},
                     {"tiny", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id + R"(","limit":1})"},
                     {"mid", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id + R"(","offset":1})"},
                     {"partial", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id + R"(","limit":5})"},
                     {"emoji", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id + R"(","offset":3,"limit":4})"},
                     {"cs7", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id + R"(","limit":18446744073709551615})"},
                     {"typo", "read_result_snapshot",
                      R"({"snapshot_id":")" + captured_id +
                          R"(","private_misspelled_offset":195})"}});
            }
            unsigned invalid = 0;
            for (std::size_t pos = 0;
                 (pos = body.find("invalid_arguments", pos)) != std::string::npos; ++pos)
                ++invalid;
            CHECK(invalid == 5);
            CHECK(body.find("offset must be a nonnegative integer") != std::string::npos);
            CHECK(body.find("limit must be an integer from 1 to 32768") != std::string::npos);
            CHECK((body.find("unexpected argument; accepted fields: snapshot_id, offset, limit") !=
                   std::string::npos));
            auto first = body.find("invalid_utf8_boundary");
            CHECK((first != std::string::npos &&
                   body.find("invalid_utf8_boundary", first + 1) != std::string::npos));
            CHECK(body.find(R"(\"content\":\"中\")") != std::string::npos);
            CHECK(body.find(R"(\"content\":\"😀\")") != std::string::npos);
            CHECK(body.find("SECRET_MIDDLE_TOKEN") != std::string::npos);
            CHECK(body.find("invalid_snapshot_id") != std::string::npos);
            return completion_text("sp-3", "Read spilled token cleanly.");
        }
    };
    LoopbackModelServer server(SnapshotModel{});
    auto out = run_with_host(
        lib_dir, dir, server.url(),
        [snap_dir = std::string(snap_dir), payload = std::string(payload)]() {
            b::NativeToolHostOptions opts;
            opts.snapshot_root.assign(snap_dir);
            opts.max_inline_chars = 180;
            ir::ToolDefinition dump_def{"big_dump", "Emit oversized payload", {{"type", "object"}}};
            opts.native_tools.push_back({b::ToolSchedule::serial,
                                         transfer::move(dump_def),
                                         "native:io.dump",
                                         "io",
                                         "Dump data",
                                         {"io"},
                                         ex::Mode::direct,
                                         [payload](b::ToolCallRequest req) {
                                             b::ToolCallResult r;
                                             r.result.value.call_id.assign(req.call_id);
                                             r.result.value.name.assign(req.tool_name);
                                             r.result.value.content.assign(payload);
                                             r.result.value.ok = true;
                                             r.result.value.status.assign("ok");
                                             r.provider_id.assign("native.dump");
                                             return b::ToolCallOutcome{transfer::move(r)};
                                         }});
            return opts;
        },
        "openai_completion");

    CHECK(server.finish() == 3);
    auto captured_id = server.observation<&SnapshotModel::captured_id>();
    CHECK(!captured_id.empty());
    CHECK(out.outbox.size() == 1 && out.outbox[0].text == "Read spilled token cleanly.");
    auto restored = b::read_cold_restore(dir, descriptors("openai_completion"));
    CHECK(restored.code == b::ColdRestoreCode::prepared && restored.memory);
    auto shell = p::decode_value(restored.module_shell);
    CHECK(shell.failure.ok());
    auto refs = shell.value["modules"]["execution"]["payload"]["result_snapshots"]["refs"];
    CHECK(refs.size() == 1);
    ir::SnapshotRef captured_ref{captured_id,
                                 snap_dir + "/" + captured_id + ".txt",
                                 "18dddc2bca7538080ba73116e9b6f06580da6227226aedd43e602dc25b20ab3f",
                                 payload.size(),
                                 "cs1",
                                 "full"};
    auto expected = b::snapshot_row(&captured_ref);
    CHECK(refs[0] == expected);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

std::string shape_tool_call_reply(std::string shape) {
    if (shape == "openai_completion")
        return completion_calls("c-1", {{"call_shape_1", "shape_echo", R"({"v":"ok"})"}});
    if (shape == "openai_response") {
        ir::Json doc = {
            {"id", "resp-1"},
            {"status", "completed"},
            {"model", "offline"},
            {"output", ir::Json::array({{{"type", "function_call"},
                                         {"id", "fc-1"},
                                         {"call_id", "call_shape_1"},
                                         {"name", "shape_echo"},
                                         {"arguments", R"({"v":"ok"})"}}})},
            {"usage", {{"input_tokens", 16}, {"output_tokens", 8}, {"total_tokens", 24}}}};
        return doc.dump();
    }
    if (shape == "anthropic_messages") {
        ir::Json doc = {{"id", "msg-1"},
                        {"type", "message"},
                        {"role", "assistant"},
                        {"model", "offline"},
                        {"content", ir::Json::array({{{"type", "tool_use"},
                                                      {"id", "call_shape_1"},
                                                      {"name", "shape_echo"},
                                                      {"input", {{"v", "ok"}}}}})},
                        {"stop_reason", "tool_use"},
                        {"usage", {{"input_tokens", 16}, {"output_tokens", 8}}}};
        return doc.dump();
    }
    // gemini_interactions
    ir::Json doc = {{"id", "int-1"},
                    {"status", "requires_action"},
                    {"steps", ir::Json::array({{{"type", "function_call"},
                                                {"id", "call_shape_1"},
                                                {"name", "shape_echo"},
                                                {"arguments", {{"v", "ok"}}}}})},
                    {"usage", {{"total_input_tokens", 16}, {"total_output_tokens", 8}}}};
    return doc.dump();
}

std::string shape_final_text_reply(std::string shape, std::string text) {
    if (shape == "openai_completion")
        return completion_text("c-2", text);
    if (shape == "openai_response") {
        ir::Json doc = {
            {"id", "resp-2"},
            {"status", "completed"},
            {"model", "offline"},
            {"output",
             ir::Json::array(
                 {{{"type", "message"},
                   {"id", "m-2"},
                   {"role", "assistant"},
                   {"status", "completed"},
                   {"content", ir::Json::array({{{"type", "output_text"}, {"text", text}}})}}})},
            {"usage", {{"input_tokens", 24}, {"output_tokens", 8}, {"total_tokens", 32}}}};
        return doc.dump();
    }
    if (shape == "anthropic_messages") {
        ir::Json doc = {{"id", "msg-2"},
                        {"type", "message"},
                        {"role", "assistant"},
                        {"model", "offline"},
                        {"content", ir::Json::array({{{"type", "text"}, {"text", text}}})},
                        {"stop_reason", "end_turn"},
                        {"usage", {{"input_tokens", 24}, {"output_tokens", 8}}}};
        return doc.dump();
    }
    // gemini_interactions
    ir::Json doc = {
        {"id", "int-2"},
        {"status", "completed"},
        {"steps",
         ir::Json::array({{{"type", "model_output"},
                           {"content", ir::Json::array({{{"type", "text"}, {"text", text}}})}}})},
        {"usage", {{"total_input_tokens", 24}, {"total_output_tokens", 8}}}};
    return doc.dump();
}

void test_all_four_shapes_active_tool_roundtrip(std::string lib_dir) {
    for (std::string shape :
         {"openai_completion", "openai_response", "anthropic_messages", "gemini_interactions"}) {
        auto dir = make_temp_dir("shape-" + shape);
        LoopbackModelServer server([shape](unsigned round, std::string body) {
            if (round == 1) {
                CHECK(body.find("shape_echo") != std::string::npos);
                return shape_tool_call_reply(shape);
            }
            CHECK(body.find("shape-ok:") != std::string::npos &&
                  body.find("call_shape_1") != std::string::npos);
            return shape_final_text_reply(shape, "Shape " + shape + " tool roundtrip OK.");
        });

        auto out = run_with_host(
            lib_dir, dir, server.url(),
            [shape]() {
                b::NativeToolHostOptions opts;
                ir::ToolDefinition def{
                    "shape_echo",
                    "Echo across shapes",
                    {{"type", "object"}, {"properties", {{"v", {{"type", "string"}}}}}}};
                opts.native_tools.push_back({b::ToolSchedule::serial,
                                             transfer::move(def),
                                             "native:shape.echo",
                                             "shape",
                                             "Shape echo",
                                             {"shape"},
                                             ex::Mode::direct,
                                             [shape](b::ToolCallRequest req) {
                                                 b::ToolCallResult r;
                                                 r.result.value.call_id.assign(req.call_id);
                                                 r.result.value.name.assign(req.tool_name);
                                                 r.result.value.content.assign(
                                                     "shape-ok:" + shape + ":" +
                                                     req.arguments["v"].get<std::string>());
                                                 r.result.value.ok = true;
                                                 r.result.value.status.assign("ok");
                                                 r.provider_id.assign("native.shape");
                                                 return b::ToolCallOutcome{transfer::move(r)};
                                             }});
                return opts;
            },
            shape);

        auto round = server.finish();
        if (round != 2 || out.outbox.size() != 1) {
            std::cerr << "shape failed: " << shape << " round=" << round
                      << " diags=" << out.diagnostics.size() << "\n";
            for (auto d : out.diagnostics)
                std::cerr << "  diag: " << d.diagnostic << "\n";
        }
        CHECK(server.finish() == 2);
        CHECK(out.outbox.size() == 1 &&
              out.outbox[0].text == "Shape " + shape + " tool roundtrip OK.");
        auto restored = b::read_cold_restore(dir, descriptors(shape));
        CHECK(restored.code == b::ColdRestoreCode::prepared && restored.memory);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
}

// English-intent ranking through the legacy search rank manifest.
class RankedFacet final {
    // 0: no rank facts, 1: every tool ranked, 2: one tool left without a record.
    const int mode_;

  public:
    std::vector<b::ToolFacetManifest::TransformRoute> transforms;
    std::uint64_t generation = 1, dispatch_generation = 1, catalog_generation = 1,
                  rank_generation = 1;
    explicit RankedFacet(int mode) : mode_(mode) {}
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept {
        b::ToolFacetManifest m;
        m.generation = generation;
        m.dispatch.generation = dispatch_generation;
        m.catalog.generation = catalog_generation;
        m.catalog.domains.assign("[]");
        auto add = [](b::ToolFacetManifest* m, char const* alias, char const* canonical,
                      char const* domain, char const* description, bool direct) {
            if (direct)
                m->provider_tools.push_back({alias, description, {{"type", "object"}}});
            m->surface.rows.push_back({alias, std::string("sig-") + alias, direct ? alias : ""});
            m->dispatch.bindings.push_back(
                {canonical, std::string(ex::singleton), m->dispatch.bindings.size() + 1});
            m->dispatch.aliases.push_back({alias, canonical,
                                           direct ? ex::Mode::direct : ex::Mode::indirect, direct,
                                           m->dispatch.aliases.size() + 1});
            m->catalog.rows.push_back({alias,
                                       alias,
                                       domain,
                                       direct ? "operation" : "introspection",
                                       "example",
                                       "python",
                                       {},
                                       std::string(R"({"alias":")") + alias + "\"}",
                                       direct ? std::string("sig-") + alias : std::string{},
                                       std::string(R"({"alias":")") + alias + "\"}"});
        };
        add(&m, "facet_math", "plugin:math.multiply", "math", "Multiplies two numbers", true);
        add(&m, "facet_weather", "plugin:weather.report", "weather", "Reports the weather forecast",
            false);
        lease::access::make_rw(m.transform_routes).assign(transforms);
        if (mode_ == 0)
            return m;
        auto words = [](std::initializer_list<char const*> items) {
            ex::search::Words out;
            for (auto* item : items)
                out.push_back(item);
            return out;
        };
        ex::search::Manifest rank{rank_generation,
                                  {{},
                                   {},
                                   {},
                                   {},
                                   {},
                                   words({"math", "weather"}),
                                   words({"never", "not", "without"}),
                                   {}},
                                  {}};
        rank.records.push_back({"facet_math",
                                "facet_math",
                                "math",
                                words({"facet", "math"}),
                                words({"facet"}),
                                words({"multiply", "numbers", "product"}),
                                words({"multiply", "numbers", "product"}),
                                {},
                                words({"multiply"}),
                                words({"multiplies"}),
                                words({"multiply", "numbers"}),
                                {},
                                {},
                                {}});
        if (mode_ == 1)
            rank.records.push_back({"facet_weather",
                                    "facet_weather",
                                    "weather",
                                    words({"facet", "weather"}),
                                    words({"facet"}),
                                    words({"weather", "forecast", "rain"}),
                                    words({"weather", "forecast", "rain"}),
                                    {},
                                    words({"forecast"}),
                                    words({"reports"}),
                                    words({"forecast", "weather"}),
                                    {},
                                    {},
                                    {}});
        m.search_rank.emplace(transfer::move(rank));
        return m;
    }
    b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest) noexcept {
        b::ToolFacetInvokeReply reply;
        reply.transport_ok = true;
        reply.transform.emplace(b::ToolTransform{"summarize", "forecast", {65535, 2.0}});
        return reply;
    }
    bool lifecycle(b::ToolFacetLifecycleKind, std::string, std::optional<n::channel::UserRoute>,
                   n::channel::TaskDestinations) noexcept {
        return true;
    }
    bool settle_delivery(std::string, b::ToolFacetDeliveryAction) noexcept {
        return true;
    }
};

class ReloadFacet final {
  public:
    static b::ToolFacetManifest manifest(std::uint64_t generation, bool weather) {
        auto m =
            take<b::ToolFacetManifest>(RankedFacet(0).describe(), std::source_location::current());
        m.generation = m.catalog.generation = m.dispatch.generation = generation;
        m.success_hints.try_emplace("facet_math", decltype(m.success_hints)::mapped_type{
                                                      {"facet_weather", "Check the forecast."}});
        m.catalog.rows.back().contract.assign(
            R"({"alias":"facet_weather","input_schema":{"type":"object"}})");
        if (weather)
            m.transform_routes.push_back({"facet_weather", "plugin:weather.report", {512, 0.7}});
        else {
            m.surface.rows.pop_back();
            m.dispatch.aliases.pop_back();
            m.dispatch.bindings.pop_back();
            m.catalog.rows.pop_back();
        }
        return m;
    }
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept {
        return manifest(1, true);
    }
    b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest req) noexcept {
        b::ToolFacetInvokeReply reply;
        reply.transport_ok = true;
        if (req.call_id == "transform" && !req.transform) {
            reply.transform.emplace(b::ToolTransform{"summarize", "forecast"});
            return reply;
        }
        reply.ok = true;
        reply.content.assign(std::to_string(req.generation));
        if (req.call_id == "hold")
            reply.delivery_token.emplace("old-delivery");
        return reply;
    }
    bool lifecycle(b::ToolFacetLifecycleKind, std::string, std::optional<n::channel::UserRoute>,
                   n::channel::TaskDestinations) noexcept {
        return true;
    }
    bool settle_delivery(std::string token, b::ToolFacetDeliveryAction) noexcept {
        return token == "old-delivery";
    }
};

enum class ManagementFault { none, withdraw, contract, cleanup, remount };
class ManagedFacet final {
    ReloadFacet base_;

  public:
    b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest req) noexcept {
        return base_.invoke(n::transfer::move(req));
    }
    bool lifecycle(b::ToolFacetLifecycleKind kind, std::string turn,
                   std::optional<n::channel::UserRoute> route,
                   n::channel::TaskDestinations dest) noexcept {
        return base_.lifecycle(kind, n::transfer::move(turn), n::transfer::move(route),
                               n::transfer::move(dest));
    }
    bool settle_delivery(std::string token, b::ToolFacetDeliveryAction action) noexcept {
        return base_.settle_delivery(n::transfer::move(token), action);
    }

  private:
    ManagementFault fault_;

  public:
    explicit ManagedFacet(ManagementFault fault) : fault_(fault) {}
    static b::ToolFacetManifest table(std::uint64_t gen, bool attached) {
        auto m = ReloadFacet::manifest(gen, attached);
        m.manageable.assign({"weather"});
        return m;
    }
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept {
        return table(1, true);
    }
    b::ToolBindingOutcome bindings(b::ToolBindingWork work) noexcept {
        if (auto* release = std::get_if<b::ToolBindingRelease>(&work)) {
            if (fault_ == ManagementFault::cleanup && release->generation == 1)
                return std::string("cleanup failed");
            return b::ToolBindingReleased{release->generation};
        }
        auto change = std::get<b::ToolBindingChange>(transfer::move(work));
        CHECK(change.provider == "pal.plugins_builtin.weather.native_tools");
        if (!change.attach && fault_ == ManagementFault::withdraw)
            return std::string("withdraw refused");
        if (change.attach && fault_ == ManagementFault::remount && change.generation == 3)
            return std::string("new import refused");
        auto candidate = table(change.generation, change.attach);
        if (fault_ == ManagementFault::contract && change.generation == 2)
            candidate.provider_tools[0].description += "invalid";
        return candidate;
    }
};

struct Capture {
    std::string scenario;
    b::ControlTextJoin watch;
    b::ControlTextDone pending;
    std::optional<b::PluginControlReply> reply;
    int wake{};
    bool drained{};
    n::LoopCommands<Capture> callbacks_{lease::access::make_rw(*this)};
    template <auto Method, class... T> auto bind(T... values) const {
        return
            [port = callbacks_.port(), ... bound = transfer::move(values)](auto... args) noexcept {
                return port->template call<Method>(bound..., transfer::move(args)...);
            };
    }

    explicit Capture(std::string mode) : scenario(transfer::move(mode)) {}
    void joined() {
        CHECK(!drained);
        drained = true;
    }
    void answer(b::PluginControlReply value) {
        CHECK(!reply);
        reply.emplace(transfer::move(value));
    }
    void deadline(int value) {
        wake = value;
    }
    int watch_text(b::ControlTextAccess access, b::ControlTextJoin done) {
        CHECK(access.endpoints.size() == 2 && access.token.size() == 32 &&
              n::posix::file_flags(access.reader) >= 0);
        if (scenario == "loan-refused")
            return UV_EBUSY;
        CHECK(!watch);
        lease::access::make_rw(watch).assign(transfer::move(done));
        return 0;
    }
    n::Enqueue collect(std::optional<std::string> name, b::ControlTextDone done) {
        if (scenario == "busy")
            return n::Enqueue::full;
        CHECK(!pending && (!name || *name == "second"));
        lease::access::make_rw(pending).assign(transfer::move(done));
        return n::Enqueue::queued;
    }
};
void test_control_capture() {
    class Observation final {
        ReloadFacet base_;

      public:
        b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest req) noexcept {
            return base_.invoke(n::transfer::move(req));
        }
        bool lifecycle(b::ToolFacetLifecycleKind kind, std::string turn,
                       std::optional<n::channel::UserRoute> route,
                       n::channel::TaskDestinations dest) noexcept {
            return base_.lifecycle(kind, n::transfer::move(turn), n::transfer::move(route),
                                   n::transfer::move(dest));
        }
        bool settle_delivery(std::string token, b::ToolFacetDeliveryAction action) noexcept {
            return base_.settle_delivery(n::transfer::move(token), action);
        }

      private:
      public:
        std::variant<b::ToolFacetManifest, std::string> describe() noexcept {
            auto value = ReloadFacet::manifest(1, true);
            value.manageable.assign({"weather"});
            value.service_deadline = true;
            value.controls.push_back({"weather", 0, 1, {}, {{"inspect", 1}}});
            return value;
        }
        int service_deadline(std::uint64_t generation, n::channel::TaskDestinations) noexcept {
            CHECK(generation == 1);
            return 91;
        }
        std::string control(std::uint64_t generation, std::string wire) noexcept {
            CHECK(generation == 1);
            auto value = ir::Json::parse(wire, nullptr, false);
            if (value["operation"] == "parse" && value["text"] == "/run")
                return R"({"kind":"inspect","scope":"weather","args":{},"confirm":false,"text_endpoints":[null,"second"],"text_run":true})";
            if (value["operation"] == "parse")
                return R"({"kind":"inspect","scope":"weather","args":{},"confirm":false,"text_endpoints":[null,"second"]})";
            CHECK(value["operation"] == "execute" && value["captures"].size() == 2 &&
                  wire.find("private-digest") == std::string::npos);
            CHECK(value["captures"][0][0] == "first" && value["captures"][1][0] == "second");
            return R"({"replies":["observed"]})";
        }
    };
    for (auto mode : {"success", "stale", "shutdown", "denied", "busy", "loan-first", "loan-last",
                      "loan-refused"}) {
        std::string scenario = mode;
        Capture probe(scenario);
        uv_loop_t loop;
        CHECK(!uv_loop_init(&loop));
        b::NativeToolHostOptions options;
        lease::access::make_rw(options.facet).assign(facet_sample<Observation>());
        options.installed_tool_plugins.assign({"weather"});
        lease::access::make_rw(options.publish_controls)
            .assign([](b::PluginCommands, b::PluginPublishBarrier) {
                return b::PluginCommandReceipt{ex::GateCode::ok, 9};
            });
        lease::access::make_rw(options.resolve_action)
            .assign([](b::PluginActionQuery) -> b::PluginActionResolution {
                return b::PluginActionDeclaration{"inspect", 1};
            });
        options.control_text.emplace("weather", probe.bind<&Capture::watch_text>());
        if (scenario != "denied")
            options.control_captures.emplace("weather", probe.bind<&Capture::collect>());
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, transfer::move(options)),
            std::source_location::current());

        auto due = host->bind_deadline([](bool enabled) { CHECK(enabled); });
        CHECK((due({}, probe.bind<&Capture::deadline>()) == n::Enqueue::queued));

        CHECK((host->control_port()(b::PluginCommandCall{"weather", "inspect", 9, 1, 1, {}},
                                    scenario.starts_with("loan") ? "/run" : "/inspect",
                                    probe.bind<&Capture::answer>()) == n::Enqueue::queued));
        uv_run(&loop, UV_RUN_DEFAULT);
        CHECK(probe.wake == 91);

        if (scenario == "denied" || scenario == "busy")
            CHECK(probe.reply && !probe.reply->ok && !probe.pending);
        else {
            CHECK(!probe.reply && probe.pending);
            CHECK((host->manage_plugin("weather", b::ToolPluginAction::reload,
                                       [](b::ToolPluginReceipt) { CHECK(false); }) ==
                   n::Enqueue::full));
            std::exchange(probe.pending, {})(
                b::ControlTextEndpoint{{1, 1, "first", "private-digest"}, "public-1"});
            CHECK(!probe.reply && probe.pending);
            if (scenario == "shutdown") {
                host->quiesce(probe.bind<&Capture::joined>());
                CHECK(!probe.drained);
            }
            std::exchange(probe.pending, {})(b::ControlTextEndpoint{
                {1, scenario == "stale" ? 2u : 1u, "second", "private-digest"}, "public-2"});
            if (scenario == "loan-first") {
                CHECK(!probe.reply && probe.watch);
                std::exchange(probe.watch, {})(b::ControlTextFault{"watcher failed"});
                CHECK(!probe.reply);
            }
            uv_run(&loop, UV_RUN_DEFAULT);
            if (scenario == "loan-last") {
                CHECK(!probe.reply && probe.watch);
                CHECK((host->manage_plugin("weather", b::ToolPluginAction::reload,
                                           [](b::ToolPluginReceipt) { CHECK(false); }) ==
                       n::Enqueue::full));
                host->quiesce(probe.bind<&Capture::joined>());
                CHECK(!probe.drained);
                std::exchange(probe.watch, {})(std::nullopt);
                CHECK(probe.drained);
            }
            CHECK(probe.reply &&
                  probe.reply->ok == (scenario == "success" || scenario == "loan-last"));
            if (scenario == "loan-first")
                CHECK(probe.reply->text.find("watcher failed") != std::string::npos);
            if (probe.reply->ok)
                CHECK(probe.reply->text == "observed");
        }
        if (!probe.drained)
            host->quiesce(probe.bind<&Capture::joined>());
        CHECK(probe.drained);
        host.reset();
        CHECK(!uv_loop_close(&loop));
    }
}

void quiesce(b::NativeToolExecutionHost* host) {
    fixture::LoopReceipt<bool> joined;
    host->quiesce([close = joined.callback()] { close(true); });
    CHECK(joined.ready());
}
b::ToolCallOutcome invoke_tool(b::NativeToolExecutionHost* host, uv_loop_t* loop,
                               b::ToolCallRequest request) {
    fixture::LoopReceipt<b::ToolCallOutcome> result;
    CHECK((host->submit_call(transfer::move(request), result.callback()) == n::Enqueue::queued));
    uv_run(loop, UV_RUN_DEFAULT);
    CHECK(result.ready());
    return result.join(loop);
}
void test_plugin_management() {
    using Action = b::ToolPluginAction;
    for (auto fault : {ManagementFault::none, ManagementFault::withdraw, ManagementFault::contract,
                       ManagementFault::cleanup, ManagementFault::remount}) {
        uv_loop_t loop;
        CHECK(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        lease::access::make_rw(options.facet).assign(facet_sample<ManagedFacet>(fault));
        options.installed_tool_plugins.assign({"weather"});
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, transfer::move(options)),
            std::source_location::current());
        CHECK((host->begin_turn("live", {}, {})));

        std::optional old = take<b::ToolCallResult>(
            invoke_tool(
                host.get(), &loop,
                {"live", "hold", "call_tool", {{"alias", "facet_weather"}}, 0, {0, 1, 0}, true}),
            std::source_location::current());
        CHECK(old->commit_delivery());
        fixture::LoopReceipt<b::ToolPluginReceipt> changed;
        auto done = changed.callback();
        CHECK((host->manage_plugin("weather", Action::reload, done) == n::Enqueue::queued));
        uv_run(&loop, UV_RUN_DEFAULT);
        std::optional<b::ToolPluginReceipt> result;
        if (changed.ready())
            result.emplace(changed.join(&loop));
        bool refused = fault == ManagementFault::withdraw || fault == ManagementFault::contract;
        if (refused)
            CHECK(result && !result->ok && !result->changed && !result->logical_unload_committed &&
                  result->attached && result->generation == 1);
        else
            CHECK(!result && host->generation() == 2 && host->indirect_tool_count() == 0);
        CHECK(old->acknowledge());
        old.reset();
        uv_run(&loop, UV_RUN_DEFAULT);
        if (changed.ready()) {
            CHECK(!result);
            result.emplace(changed.join(&loop));
        }
        CHECK(result && result->ok == (fault == ManagementFault::none) &&
              result->diagnostic.empty() == result->ok);
        if (!refused)
            CHECK(result->changed && result->logical_unload_committed &&
                  result->attached == result->ok && result->generation == (result->ok ? 3u : 2u));
        if (fault == ManagementFault::cleanup || fault == ManagementFault::remount ||
            fault == ManagementFault::contract) {
            result.reset();
            CHECK((host->manage_plugin("weather",
                                       fault == ManagementFault::contract ? Action::reload
                                                                          : Action::attach,
                                       done) == n::Enqueue::queued));
            uv_run(&loop, UV_RUN_DEFAULT);
            CHECK(changed.ready());
            result.emplace(changed.join(&loop));
            if (fault == ManagementFault::cleanup)
                CHECK(result && !result->ok && !result->attached && !result->changed &&
                      result->diagnostic == "cleanup failed");
            else
                CHECK(result && result->ok && result->attached && result->generation == 4);
        }
        host->end_turn("live");
        quiesce(host.get());
        host.reset();
        CHECK(uv_loop_close(&loop) == 0);
    }
}
// Inject at SQLite's actual commit boundary. The commit hook vetoes
// before durability. A WAL hook can report failure after durability.
enum class PreferenceFault { rollback, durable, unavailable };

// Each iteration waits for the host and unregisters the extension before
// resetting this probe. SQLite may call its hooks on another worker.
struct PreferenceSignals {
    n::detail::Notification wrote, readable;
};
// sqlite3_auto_extension is process-wide and has no user-data slot.
auto const preference_signals = n::storage::try_owner<PreferenceSignals>();
int refuse_commit() noexcept {
    CHECK(preference_signals->wrote.try_notify());
    return 1;
}
int fail_after_commit() noexcept {
    CHECK(preference_signals->wrote.try_notify());
    return SQLITE_IOERR;
}
void install_wal_probe(sqlite3* db) noexcept {
    fixture::sqlite::on_wal<fail_after_commit>(db);
}
int allow_read(int op) noexcept {
    return op == SQLITE_READ ? SQLITE_DENY : SQLITE_OK;
}
template <PreferenceFault fault> int preference_extension(sqlite3* db) noexcept {
    if constexpr (fault == PreferenceFault::rollback)
        fixture::sqlite::on_commit<refuse_commit>(db);
    else {
        // SQLite installs its default WAL autocheckpoint after extension initialization.
        auto code = fixture::sqlite::on_statement<install_wal_probe>(db);
        if (code != SQLITE_OK)
            return code;
    }
    if constexpr (fault == PreferenceFault::unavailable) {
        if (preference_signals->wrote.sent() && !preference_signals->readable.sent())
            return fixture::sqlite::authorize<allow_read>(db);
    }
    return SQLITE_OK;
}
b::ToolPluginReceipt preference_action(b::NativeToolExecutionHost* host, uv_loop_t* loop,
                                       b::ToolPluginAction action) {
    fixture::LoopReceipt<b::ToolPluginReceipt> result;
    CHECK((host->manage_plugin("weather", action, result.callback()) == n::Enqueue::queued));
    uv_run(loop, UV_RUN_DEFAULT);
    CHECK(result.ready());
    return result.join(loop);
}
template <PreferenceFault fault> void test_preference_mode() {
    using Action = b::ToolPluginAction;
    for (bool enabling : {false, true}) {
        auto dir = make_temp_dir("preference");
        auto path = dir + "/settings.db";
        sqlite3* db = nullptr;
        CHECK((sqlite3_open(path.c_str(), &db) == SQLITE_OK));
        CHECK((
            sqlite3_exec(
                db,
                "PRAGMA journal_mode=WAL;CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT,updated_at TEXT);",
                nullptr, nullptr, nullptr) == SQLITE_OK));
        CHECK(sqlite3_close(db) == SQLITE_OK);
        uv_loop_t loop;
        CHECK(!uv_loop_init(&loop));
        b::NativeToolHostOptions options;
        options.preference_database.assign(path);
        options.installed_tool_plugins.assign({"weather"});
        if (enabling)
            options.default_disabled_tool_plugins.assign({"weather"});
        lease::access::make_rw(options.facet)
            .assign(facet_sample<ManagedFacet>(ManagementFault::none));
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, transfer::move(options)),
            std::source_location::current());
        if (enabling) {
            auto disabled = preference_action(host.get(), &loop, Action::disable);
            CHECK(disabled.ok && !disabled.attached && !disabled.enabled &&
                  disabled.generation == 2);
            // The missing row must resolve through this manifest's disabled default.
            CHECK((sqlite3_open(path.c_str(), &db) == SQLITE_OK));
            CHECK((sqlite3_exec(db, "DELETE FROM pal_runtime_settings", nullptr, nullptr,
                                nullptr) == SQLITE_OK));
            CHECK(sqlite3_close(db) == SQLITE_OK);
        }
        const auto generation = enabling ? 3u : 2u;
        preference_signals->wrote.reset();
        preference_signals->readable.reset();
        using Hook = fixture::sqlite::Extension<preference_extension<fault>>;
        CHECK(Hook::install() == SQLITE_OK);
        auto first =
            preference_action(host.get(), &loop, enabling ? Action::enable : Action::disable);
        CHECK(!first.ok && first.preference_unknown && !first.reconciliation_only &&
              first.changed && first.logical_unload_committed != enabling &&
              first.attached == enabling && first.generation == generation);
        CHECK(preference_signals->wrote.sent() &&
              first.enabled == (fault == PreferenceFault::durable ? enabling : !enabling));
        if (fault == PreferenceFault::unavailable) {
            auto failed = preference_action(host.get(), &loop, Action::reload);
            CHECK(!failed.ok && failed.reconciliation_only && failed.preference_unknown &&
                  !failed.changed && !failed.logical_unload_committed &&
                  failed.generation == generation);
            preference_signals->readable.notify();
            auto observed =
                preference_action(host.get(), &loop, enabling ? Action::disable : Action::enable);
            CHECK(!observed.ok && observed.reconciliation_only && !observed.preference_unknown &&
                  observed.enabled == enabling && !observed.changed &&
                  observed.attached == enabling && observed.generation == generation);
            CHECK(observed.diagnostic.find("not submitted") != std::string::npos);
        }
        CHECK(preference_signals->wrote.sent() && Hook::withdraw() == 1);
        auto attach = preference_action(host.get(), &loop, Action::attach);
        CHECK(attach.ok == (fault == PreferenceFault::rollback ? !enabling : enabling) &&
              attach.attached == (enabling || attach.ok));
        auto enabled = preference_action(host.get(), &loop, Action::enable);
        CHECK(enabled.ok && enabled.attached && enabled.enabled && enabled.generation == 3);
        quiesce(host.get());
        host.reset();
        CHECK(!uv_loop_close(&loop));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        CHECK(!ec);
    }
}

void test_preference_observation() {
    CHECK(preference_signals != nullptr);
    test_preference_mode<PreferenceFault::rollback>();
    test_preference_mode<PreferenceFault::durable>();
    test_preference_mode<PreferenceFault::unavailable>();
}
void test_live_registry() {
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    b::NativeToolHostOptions options;
    lease::access::make_rw(options.facet).assign(facet_sample<ReloadFacet>());
    auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
        b::NativeToolExecutionHost::create(&loop, transfer::move(options)),
        std::source_location::current());
    DirectCall probe{transfer::move(host)};
    auto frozen = probe.host->frozen_tools();
    auto identity = ir::tool_definitions(&frozen).data();
    CHECK((identity && probe.host->generation() == 1 && probe.host->begin_turn("live", {}, {})));
    auto retire = probe.bind<&DirectCall::retire>();
    auto changed = ReloadFacet::manifest(2, false);
    changed.provider_tools[0].description += "changed";
    CHECK((probe.host->publish_routes(1, transfer::move(changed), retire)->code ==
           b::ToolHostCode::surface_error));
    CHECK((probe.host->publish_routes(0, ReloadFacet::manifest(2, false), retire).has_value()));
    CHECK((probe.host->publish_routes(1, ReloadFacet::manifest(1, false), retire).has_value()));
    CHECK(probe.host->generation() == 1 && probe.drained.empty());
    auto weather = [](std::string call) {
        return b::ToolCallRequest{
            "live",      transfer::move(call),
            "call_tool", {{"alias", "facet_weather"}, {"arguments", ir::Json::object()}},
            0,           {0, 1, 0},
            true};
    };
    CHECK(std::holds_alternative<b::ToolTransform>(
        invoke_tool(probe.host.get(), &loop, weather("transform"))));
    CHECK((probe.host->submit_call(weather("hold"), probe.bind<&DirectCall::capture>()) ==
           n::Enqueue::queued));
    CHECK((!probe.host->publish_routes(1, ReloadFacet::manifest(2, false), retire)));
    CHECK(probe.host->generation() == 2 && probe.drained.empty() &&
          probe.host->indirect_tool_count() == 0);
    auto current = probe.host->frozen_tools();
    CHECK(ir::tool_definitions(&current).data() == identity);
    auto absent = take<b::ToolCallResult>(invoke_tool(probe.host.get(), &loop, weather("absent")),
                                          std::source_location::current());
    CHECK(!absent.result.value.ok && probe.held && probe.held->result.value.content == "1");
    auto direct = take<b::ToolCallResult>(
        invoke_tool(probe.host.get(), &loop,
                    {"live", "direct", "facet_math", ir::Json::object(), 0, {0, 1, 0}, true}),
        std::source_location::current());
    CHECK(!direct.success_hint && direct.result.value.content == "2" &&
          probe.held->commit_delivery() && probe.held->acknowledge());
    probe.held.reset();
    CHECK(probe.drained.empty());
    auto resume = weather("transform");
    resume.transform.emplace(b::ToolTransformResult{true, "answer"});
    auto stale = resume;
    stale.round_index++;
    CHECK(take<n::Fault>(invoke_tool(probe.host.get(), &loop, transfer::move(stale)),
                         std::source_location::current())
              .kind == n::FaultKind::stale);
    auto result = take<b::ToolCallResult>(invoke_tool(probe.host.get(), &loop, resume),
                                          std::source_location::current());
    CHECK(result.result.value.content == "1" && probe.drained == std::vector<std::uint64_t>{1});
    CHECK(take<n::Fault>(invoke_tool(probe.host.get(), &loop, transfer::move(resume)),
                         std::source_location::current())
              .kind == n::FaultKind::stale);
    CHECK((!probe.host->publish_routes(2, ReloadFacet::manifest(3, true), retire)));
    CHECK(take<b::ToolCallResult>(invoke_tool(probe.host.get(), &loop, weather("new")),
                                  std::source_location::current())
              .result.value.content == "3");
    auto restored = take<b::ToolCallResult>(
        invoke_tool(probe.host.get(), &loop,
                    {"live", "restored", "facet_math", ir::Json::object(), 0, {0, 1, 0}, true}),
        std::source_location::current());
    CHECK(restored.success_hint.has_value());
    CHECK(std::holds_alternative<b::ToolTransform>(
        invoke_tool(probe.host.get(), &loop, weather("transform"))));
    CHECK((!probe.host->publish_routes(3, ReloadFacet::manifest(4, false), retire)));
    CHECK((probe.drained == std::vector<std::uint64_t>({1, 2})));
    probe.host->end_turn("live");
    CHECK((probe.drained == std::vector<std::uint64_t>({1, 2, 3})));
    CHECK((probe.host->begin_turn("next", {}, {})));
    {
        auto delivery = take<b::ToolCallResult>(
            invoke_tool(probe.host.get(), &loop,
                        {"next", "hold", "facet_math", ir::Json::object(), 0, {0, 1, 0}, true}),
            std::source_location::current());
        CHECK(delivery.commit_delivery());
        auto acknowledge = delivery.acknowledge;
        lease::access::make_rw(delivery).assign(b::ToolCallResult{});
        CHECK((!probe.host->publish_routes(4, ReloadFacet::manifest(5, true), retire)));
        CHECK(probe.drained.back() == 3 && acknowledge());
    }
    CHECK(probe.drained.back() == 4);
    probe.host->end_turn("next");
    quiesce(probe.host.get());
    CHECK((probe.host->publish_routes(5, ReloadFacet::manifest(6, true), retire).has_value()));
    probe.host.reset();
    CHECK(uv_loop_close(&loop) == 0);
}

void test_transform_scope() {
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    using Route = b::ToolFacetManifest::TransformRoute;
    auto create = [](uv_loop_t* target, std::vector<Route> routes) {
        b::NativeToolHostOptions options;
        RankedFacet facet(1);
        lease::access::make_rw(facet.transforms).assign(transfer::move(routes));
        lease::access::make_rw(options.facet)
            .assign(facet_sample<RankedFacet>(n::transfer::move(facet)));
        return b::NativeToolExecutionHost::create(target, transfer::move(options));
    };
    Route weather{"facet_weather", "plugin:weather.report", {512, 0.7}};
    for (auto invalid :
         std::vector<std::vector<Route>>{{weather, weather},
                                         {{"facet_weather", "plugin:math.multiply", {512, 0.7}}},
                                         {{"facet_math", "plugin:math.multiply", {512, 0.7}}},
                                         {{"facet_weather", "plugin:weather.report", {0, 0.7}}}}) {
        CHECK(take<b::ToolHostError>(create(&loop, transfer::move(invalid)),
                                     std::source_location::current())
                  .code == b::ToolHostCode::facet_error);
    }
    for (bool permit : {false, true}) {
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            create(&loop, permit ? std::vector<Route>{weather} : std::vector<Route>{}),
            std::source_location::current());
        auto done = invoke_tool(host.get(), &loop,
                                {"rank",
                                 "probe",
                                 "call_tool",
                                 {{"alias", "facet_weather"}, {"arguments", ir::Json::object()}},
                                 0,
                                 {0, 1, 0},
                                 true});
        if (permit) {
            auto transform =
                take<b::ToolTransform>(transfer::move(done), std::source_location::current());
            CHECK(transform.policy.output_tokens == 512 && transform.policy.temperature == 0.7);
        } else
            CHECK(take<n::Fault>(transfer::move(done), std::source_location::current()).kind ==
                  n::FaultKind::schema);
        quiesce(host.get());
    }
    CHECK(uv_loop_close(&loop) == 0);
}

struct RankQuery {
    b::NativeToolExecutionHost* host;
    uv_loop_t* loop;
    b::ToolCallOutcome invoke(std::string name, ir::Json args, bool allowed) {
        return invoke_tool(
            host, loop,
            {"rank", "probe", transfer::move(name), transfer::move(args), 0, {0, 1, 0}, allowed});
    }
    b::ToolCallOutcome invoke(std::string name, ir::Json args) {
        return invoke(transfer::move(name), transfer::move(args), true);
    }
    void verify() {
        auto revoked = take<n::Fault>(invoke("search_tools", ir::Json::object(), false),
                                      std::source_location::current());
        CHECK(revoked.kind == n::FaultKind::revoked);
        auto reject = [this](std::string name, ir::Json args, std::string_view expected) {
            auto result =
                take<b::ToolCallResult>(invoke(transfer::move(name), transfer::move(args)),
                                        std::source_location::current());
            CHECK(!result.result.value.ok && result.receipt &&
                  result.receipt->kind == b::InvocationKind::rejected);
            CHECK(result.receipt->effect == ir::Effect::not_started &&
                  result.receipt->retry == ex::Retry::correct_input);
            auto body = take<ir::Json>(ir::parse_json(result.result.value.content),
                                       std::source_location::current());
            CHECK(body["error"]["code"] == "invalid_arguments");
            CHECK(body["error"]["message"].get<std::string>().find(expected) != std::string::npos);
            CHECK(result.result.value.content.find("opaque-fixture-key") == std::string::npos);
        };
        reject("search_tools", {{"namespace", "invalid_namespace"}, {"query", "multiply numbers"}},
               "namespace must be");
        reject("search_tools", {{"top_k", 6}}, "top_k must be an integer from 1 to 5");
        reject("search_tools", {{"limit", 6}}, "limit must be an integer from 1 to 5");
        reject("search_tools", {{"opaque-fixture-key", true}}, "accepted fields");
        reject("search_tools", {{"query", 2}}, "query must be a string");
        reject("man_tool", ir::Json::object(), "name is required");
        reject("man_tool", {{"name", 42}}, "name must be a string");
        reject("man_tool", {{"name", "search_tools"}, {"view", false}}, "view must be");
        reject("call_tool", {{"name", "facet_weather"}, {"args", ir::Json::array()}},
               "args must be a JSON object");
        reject("call_tool", {{"alias", "facet_weather"}, {"arguments", ir::Json::array()}},
               "arguments must be a JSON object");
        reject("call_tool", {{"name", "  "}}, "name must not be blank");
        auto invalid_recall = [](ir::Json args, std::string_view expected) {
            auto result = b::recall_tool::decode(transfer::move(args));
            CHECK(take<ir::Error>(transfer::move(result), std::source_location::current())
                      .diagnostic.starts_with(expected));
        };
        invalid_recall({{"queries", {"a", 4}}}, "queries must be an array of strings");
        invalid_recall({{"topic_scope", true}}, "topic_scope must be an array of strings");
        invalid_recall({{"view", "other"}}, "view must be origin or summary");
        invalid_recall({{"provider_id", " "}}, "provider_id must be a nonblank string or null");
        invalid_recall({{"opaque-fixture-key", true}}, "unexpected argument");
        auto recall =
            take<n::memory::recall::Input>(b::recall_tool::decode({{"queries", {"a"}},
                                                                   {"provider_id", nullptr},
                                                                   {"mem_ref", nullptr},
                                                                   {"limit", 10}}),
                                           std::source_location::current());
        CHECK(recall.queries == std::vector<std::string>{"a"} && recall.limit == 10 &&
              recall.provider.empty() && recall.mem_ref.empty());
        auto scoped = [this](ir::Json query) {
            auto result = take<b::ToolCallResult>(invoke("search_tools", transfer::move(query)),
                                                  std::source_location::current());
            CHECK(result.result.value.ok);
            return take<ir::Json>(ir::parse_json(result.result.value.content),
                                  std::source_location::current());
        };
        auto directory = scoped({{"domain", " Math "}});
        CHECK(directory["returned_count"] == 0 && directory["directory"]["total_count"] == 1 &&
              directory["directory"]["tools"][0]["alias"] == "facet_math");
        auto exact = scoped({{"domain", "math"}, {"query", "facet_math"}, {"facets", true}});
        CHECK(exact["returned_count"] == 1 && exact["hits"][0]["alias"] == "facet_math" &&
              !exact["hits"][0].contains("score") &&
              exact["facets"]["modules"][0]["module_id"] == "python");
        auto excluded = scoped({{"domain", "math"}, {"query", "facet_weather"}});
        CHECK(excluded["returned_count"] == 0 && excluded["directory"]["total_count"] == 1);
        auto empty = scoped({{"domain", "math"}, {"namespace", "inspect"}});
        CHECK(empty["returned_count"] == 0 && !empty.contains("directory"));
        reject("search_tools", {{"module_name", "python"}, {"module_id", "python"}},
               "specify only one of module_name and module_id");
        auto filtered = take<b::ToolCallResult>(
            invoke("search_tools", {{"query", "multiply numbers"}, {"module_id", "absent"}}),
            std::source_location::current());
        CHECK(filtered.result.value.ok &&
              take<ir::Json>(ir::parse_json(filtered.result.value.content),
                             std::source_location::current())["returned_count"] == 0);
        reject("search_tools", {{"tags", {"math", 1}}}, "tags must contain only strings");
        reject("search_tools", {{"limit", std::numeric_limits<std::uint64_t>::max()}},
               "limit must be an integer from 1 to 5");
        reject("man_tool", {{"name", "facet_math"}, {"alias", "facet_weather"}},
               "specify only one of name and alias");
        reject("call_tool", {{"alias", "facet_weather"}, {"args", ir::Json::object()}},
               "use arguments with alias, not args");
        auto manual = take<b::ToolCallResult>(invoke("man_tool", {{"name", "search_tools"}}),
                                              std::source_location::current());
        CHECK(manual.result.value.ok &&
              manual.result.value.content.find("introspection") != std::string::npos);
        for (auto ns : {"inspect", "introspection", "action", "operation"}) {
            auto result =
                take<b::ToolCallResult>(invoke("search_tools", {{"namespace", ns},
                                                                {"query", "multiply numbers"},
                                                                {"family", "example"},
                                                                {"module_name", "python"}}),
                                        std::source_location::current());
            auto parsed = take<ir::Json>(ir::parse_json(result.result.value.content),
                                         std::source_location::current());
            CHECK(result.result.value.ok &&
                  parsed["returned_count"] == (std::string_view(ns).starts_with("i") ? 0 : 1));
        }
        auto search = [this](char const* query, unsigned index) {
            auto value = take<b::ToolCallResult>(invoke_tool(host, loop,
                                                             {"rank",
                                                              "rank-" + std::to_string(index),
                                                              "search_tools",
                                                              ir::Json{{"query", query}},
                                                              index,
                                                              {0, 1, 0},
                                                              true}),
                                                 std::source_location::current());
            CHECK(!value.commit_delivery && !value.acknowledge);
            auto result = take<ir::Json>(ir::parse_json(value.result.value.content),
                                         std::source_location::current());
            CHECK(!result.is_null());
            return result;
        };
        // A two-word intent finds the tool although neither word is in its alias.
        auto hit = search("multiply numbers", 0);
        CHECK(hit["returned_count"] == 1 && hit["hits"][0]["alias"] == "facet_math" &&
              !hit["hits"][0].contains("score"));
        CHECK(hit["total_count"] == 1 && hit["omitted_weaker_count"] == 0);
        auto other = search("weather forecast", 1);
        CHECK(other["returned_count"] == 1 && other["hits"][0]["alias"] == "facet_weather");
        auto miss = search("zebra unrelated", 2);
        CHECK(miss["returned_count"] == 0 && miss["hits"].empty());
        CHECK(miss["usage_hint"].get<std::string>().starts_with("No tools matched."));
    }
};
void test_facet_search_rank() {
    for (unsigned mismatch = 0; mismatch < 4; ++mismatch) {
        uv_loop_t loop;
        CHECK(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        RankedFacet facet(1);
        if (mismatch == 0)
            facet.generation = facet.dispatch_generation = facet.catalog_generation =
                facet.rank_generation = 0;
        if (mismatch == 1)
            facet.dispatch_generation = 2;
        if (mismatch == 2)
            facet.catalog_generation = 2;
        if (mismatch == 3)
            facet.rank_generation = 2;
        lease::access::make_rw(options.facet)
            .assign(facet_sample<RankedFacet>(n::transfer::move(facet)));
        auto error = take<b::ToolHostError>(
            b::NativeToolExecutionHost::create(&loop, transfer::move(options)),
            std::source_location::current());
        CHECK(error.code == b::ToolHostCode::invalid_manifest &&
              error.diagnostic == "inconsistent tool facet generation");
        CHECK(uv_loop_close(&loop) == 0);
    }
    {
        uv_loop_t loop;
        CHECK(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        lease::access::make_rw(options.facet).assign(facet_sample<RankedFacet>(1));
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, transfer::move(options)),
            std::source_location::current());
        CHECK(host->indirect_tool_count() == 1);
        RankQuery{host.get(), &loop}.verify();
        quiesce(host.get());
        host.reset();
        CHECK(uv_loop_close(&loop) == 0);
    }
    {
        // Rank facts are all or nothing: a facet tool without a record refuses the host.
        uv_loop_t loop;
        CHECK(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        lease::access::make_rw(options.facet).assign(facet_sample<RankedFacet>(2));
        auto created = b::NativeToolExecutionHost::create(&loop, transfer::move(options));
        auto* err = std::get_if<b::ToolHostError>(&created);
        CHECK(err != nullptr && err->code == b::ToolHostCode::invalid_manifest &&
              err->diagnostic.find("facet_weather") != std::string::npos);
        CHECK(uv_loop_close(&loop) == 0);
    }
}
void test_invocation_failures() {
    using enum b::InvocationKind;
    using n::execution::Retry;
    using n::ir::Effect;
    for (auto code : {"unknown_tool", "invalid_arguments", "policy_denied", "approval_denied",
                      "approval_unavailable", "approval_expired", "approval_cancelled",
                      "handler_error", "invalid_tool_outcome"}) {
        std::string name(code);
        bool argument = name == "unknown_tool" || name == "invalid_arguments";
        bool started = name == "handler_error" || name == "invalid_tool_outcome";
        auto reply = b::invocation_failure(
            name, "provider",
            argument || name == "policy_denied" || name == "handler_error" ? "a\n\"文" : "");
        CHECK(reply && reply->transport_ok && !reply->ok && !reply->delivery_token &&
              reply->provider_id == "provider");
        CHECK(reply->receipt && reply->receipt->valid(false));
        CHECK(reply->receipt->kind == (started ? failed : rejected));
        CHECK(reply->receipt->effect == (started ? Effect::unknown : Effect::not_started));
        CHECK(reply->receipt->retry == (started    ? Retry::reconcile_first
                                        : argument ? Retry::correct_input
                                                   : Retry::do_not_retry));
        CHECK(reply->status == (started || argument ? "error" : "rejected"));
        CHECK(reply->content == reply->structured_json);
        auto guidance = nlohmann::json::parse(reply->model_metadata_json, nullptr, false);
        CHECK(guidance.is_object() && !guidance["recovery"].empty());
        auto parsed = nlohmann::json::parse(reply->content, nullptr, false);
        CHECK(parsed.is_object() && parsed["ok"] == false &&
              parsed["error"]["code"] == (name == "policy_denied" ? "approval_denied" : name));
        CHECK(parsed["error"]["retry"] == (started    ? "reconcile_first"
                                           : argument ? "correct_input"
                                                      : "do_not_retry"));
        if (name == "handler_error")
            CHECK((
                reply->content ==
                R"({"ok": false, "error": {"code": "handler_error", "message": "a\n\"\u6587", "retry": "reconcile_first"}})"));
    }
    CHECK((!b::invocation_failure("approval_approved", "provider", "")));
    CHECK((!b::invocation_failure("approval_denied", "provider", "forged")));
    CHECK((!b::invocation_failure("invalid_tool_outcome", "provider", "forged")));
}
} // namespace

void test_native_schedule_single_source() {
    for (auto key : {"is_parallel_safe", "lifecycle_access"}) {
        uv_loop_t loop;
        CHECK(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        b::NativeToolSpec spec{b::ToolSchedule::exclusive};
        spec.definition.name.assign("test_tool");
        spec.definition.description.assign("Check scheduling");
        wire_json::replace(&spec.definition.input_schema, {{"type", "object"}});
        spec.canonical.assign("native:test");
        spec.domain.assign("test");
        lease::access::make_rw(spec.handler).assign([](b::ToolCallRequest) -> b::ToolCallOutcome {
            return b::ToolCallResult{};
        });
        auto* facts = &spec.discovery.emplace();
        facts->module.assign("test");
        facts->name_space.assign("operation");
        facts->rank.alias.assign(spec.definition.name);
        facts->rank.lower_alias.assign(spec.definition.name);
        facts->rank.domain.assign(spec.domain);
        if (std::string_view(key) == "is_parallel_safe")
            wire_json::put(&facts->contract["execution"], key, true);
        else
            wire_json::put(&facts->contract["execution"], key, "shared");
        options.native_tools.push_back(transfer::move(spec));
        auto error = take<b::ToolHostError>(
            b::NativeToolExecutionHost::create(&loop, transfer::move(options)),
            std::source_location::current());
        CHECK(error.code == b::ToolHostCode::invalid_manifest &&
              error.diagnostic.find("ToolSchedule") != std::string::npos);
        CHECK(uv_loop_close(&loop) == 0);
    }
}

void test_group_abort() {
    auto merge = [](n::Fault primary, b::ToolCallOutcome pending) {
        b::merge_group_abort(&primary, &pending);
        return primary;
    };
    using enum n::Extent;
    auto failure = [] { return n::Fault{n::FaultKind::schema, n::Extent::not_applied, "first"}; };
    for (auto extent : {not_applied, applied, uncertain}) {
        auto combined = merge(failure(), n::Fault{n::FaultKind::transport, extent, "second"});
        CHECK(combined.kind == n::FaultKind::schema && combined.diagnostic.find("first") == 0 &&
              combined.diagnostic.find("second") != std::string::npos);
        CHECK(combined.extent == (extent == not_applied ? not_applied : uncertain));
        CHECK((merge(transfer::move(combined), failure()).extent ==
               (extent == not_applied ? not_applied : uncertain)));
    }
    b::ToolCallResult slot;
    CHECK((merge(failure(), slot).extent == uncertain));
    slot.receipt.emplace(b::InvocationReceipt{b::InvocationKind::complete, ir::Effect::none});
    CHECK((merge(failure(), slot).extent == not_applied));
    slot.result.value.effect.emplace(ir::Effect::applied);
    CHECK((merge(failure(), slot).extent == uncertain));
    slot.result.value.effect.emplace(ir::Effect::none);
    slot.receipt->effect = ir::Effect::unknown;
    CHECK((merge(failure(), slot).extent == uncertain));
}

int main(int argc, char** argv) {
    test_native_schedule_single_source();
    test_group_abort();
    CHECK(argc >= 2);
    static_assert(!std::is_default_constructible_v<b::NativeToolSpec>);
    ir::Json declaration = {{"lifecycle_access", "shared"}};
    CHECK(!b::scheduling_valid(&declaration));
    wire_json::put(&declaration, "is_parallel_safe", 1);
    CHECK(!b::scheduling_valid(&declaration));
    wire_json::put(&declaration, "is_parallel_safe", true);
    CHECK(b::scheduling_valid(&declaration));
    wire_json::put(&declaration, "lifecycle_access", "exclusive");
    CHECK(!b::scheduling_valid(&declaration));
    wire_json::put(&declaration, "is_parallel_safe", false);
    CHECK(b::scheduling_valid(&declaration));
    wire_json::put(&declaration["search_contract"]["execution"], "is_parallel_safe", true);
    CHECK(!b::scheduling_valid(&declaration));
    test_invocation_failures();
    std::string lib_dir = argv[1];
    test_pure_native_discovery_and_execution(lib_dir);
    test_tool_declared_context_follows_the_batch(lib_dir);
    test_async_facet_worker_delivery_and_truncation(lib_dir);
    test_snapshot_spill_and_native_read_result_snapshot(lib_dir);
    test_all_four_shapes_active_tool_roundtrip(lib_dir);
    test_live_registry();
    test_plugin_management();
    test_control_capture();
    test_preference_observation();
    test_transform_scope();
    test_facet_search_rank();
    std::cout
        << "native tool execution host passed (4 shapes + delivery lifetime + snapshot spill + facet search rank)\n";
    return 0;
}
