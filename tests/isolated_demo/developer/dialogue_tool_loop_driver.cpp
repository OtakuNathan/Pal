#include "loopback_model_server.hpp"
#include <array>
#include <pal_native/transfer.hpp>
#include <pal_native/storage/owner.hpp>
#include <pal_native/interop/uv/handle.hpp>
#include <pal_native/bind_once.hpp>
#include <pal_native/loop_commands.hpp>
#include "../../../src/detail/notification.hpp"
#include <pal_native/json_write.hpp>
#include "fixture_text_sink.hpp"
#include <utility>
#include "../../../src/bootstrap/dialogue.hpp"
#include "../../../src/bootstrap/dialogue_effects.hpp"
#include "../../../src/bootstrap/tool_execution_port.hpp"
#include "../../../src/persistence/runtime_key.hpp"
#include "pal_native/resident.hpp"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <poll.h>
#include <source_location>
#include <sqlite3.h>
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
namespace pr = pal::native_v1::prompt;
namespace h = pal::native_v1::history;
namespace ir = pal::native_v1::ir;

namespace wire_json = n::wire_json;
namespace {
void check(bool ok, std::source_location where) {
    if (!ok) {
        std::cerr << "native dialogue tool loop failed at line " << where.line() << '\n';
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

template <class T, class V> T take(V value, std::source_location where) {
    check(std::holds_alternative<T>(value), where);
    return std::get<T>(transfer::move(value));
}
b::ColdRestoreInput descriptors() {
    return {{"pal:resident", {{"memory", "6", {"6"}, 100}}, p::manifest::Mode::compile, {}, {}},
            {"openai_completion"},
            ""};
}
const std::string kDigest(64, 'b');

using fixture::LoopbackModelServer;
std::string completion_tools_json(std::string id, std::string mid_text,
                                  std::vector<std::pair<std::string, std::string>> calls) {
    ir::Json tool_calls = ir::Json::array();
    for (auto [call_id, args] : calls) {
        tool_calls.push_back({{"id", call_id},
                              {"type", "function"},
                              {"function", {{"name", "echo_tool"}, {"arguments", args}}}});
    }
    ir::Json msg = {{"role", "assistant"}, {"tool_calls", transfer::move(tool_calls)}};
    if (!mid_text.empty())
        wire_json::put(&msg, "content", mid_text);
    else
        wire_json::put(&msg, "content", nullptr);
    ir::Json doc = {
        {"id", id},
        {"object", "chat.completion"},
        {"model", "offline"},
        {"choices",
         ir::Json::array(
             {{{"index", 0}, {"message", transfer::move(msg)}, {"finish_reason", "tool_calls"}}})},
        {"usage", {{"prompt_tokens", 16}, {"completion_tokens", 8}, {"total_tokens", 24}}}};
    return doc.dump();
}

std::string completion_text_json(std::string id, std::string text) {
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

ir::ToolBatch make_echo_tools() {
    ir::ToolDefinition def;
    def.name.assign("echo_tool");
    def.description.assign("Echo value");
    wire_json::replace(&def.input_schema, {{"type", "object"},
                                           {"properties", {{"v", {{"type", "string"}}}}},
                                           {"required", ir::Json::array({"v"})}});
    return take<ir::ToolBatch>(ir::NativeValues::seal_tools({transfer::move(def)}),
                               std::source_location::current());
}

m::MountInput make_mount(std::string dir, std::string url) {
    auto root = std::filesystem::path(dir);
    return {(root / "pal_model_openai_completion.so").string(),
            "endpoint",
            "offline",
            transfer::move(url),
            "openai_completion",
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
        {"openai_completion", "endpoint", "offline"},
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

enum class ToolCase { echo, acknowledge, bad_encoding, invalid_context, ack_failure, rollback };
enum class Injection { none, interject, interrupt };
struct Scenario {
    ToolCase tool = ToolCase::echo;
    Injection injection = Injection::none;
    std::uint64_t delay_ms = 2;
    bool observation = false;
    bool tools_enabled = true;
};
struct ToolLog {
    std::vector<b::ToolCallRequest> tool_calls;
    std::vector<std::string> tool_began, tool_sealed, tool_interrupted, tool_ended;
    bool committed{}, aborted{};
    std::vector<std::string> acknowledgments;
    unsigned whole{};
};

// Asynchronous libuv timer-driven ToolExecutionPort for testing real FF suspension/resumption.
class FixtureToolPort final {
    using ToolPort = n::port::Member<b::ToolExecutionPort, FixtureToolPort>;
    ToolPort execution_{this};
    uv_loop_t* loop_;
    ir::ToolBatch tools_;
    lease::access::exclusive_access<ToolLog> log_;
    Scenario scenario_;
    n::LoopCommands<FixtureToolPort> callbacks_{lease::access::make_rw(*this)};
    template <auto Method> auto bind() const {
        return [p = callbacks_.port()](auto... args) noexcept {
            return p->template call<Method>(transfer::move(args)...);
        };
    }
    bool commit() {
        log_->committed = true;
        return scenario_.tool != ToolCase::rollback;
    }
    bool abort() {
        log_->aborted = true;
        return true;
    }
    bool acknowledge(std::string call) {
        log_->acknowledgments.push_back(transfer::move(call));
        return scenario_.tool != ToolCase::ack_failure;
    }
    void published(std::string scope) {
        CHECK(scope == "scope-a" && scenario_.tool != ToolCase::rollback);
        ++log_->whole;
    }
    b::ToolCallResult echo(b::ToolCallRequest req) {
        std::string v = req.arguments.contains("v") && req.arguments["v"].is_string()
                            ? req.arguments["v"].get<std::string>()
                            : "";
        b::ToolCallResult out;
        out.result.value.call_id.assign(req.call_id);
        out.result.value.name.assign(req.tool_name);
        out.result.value.content.assign("echo:" + v);
        out.result.value.ok = true;
        out.result.value.status.assign("ok");
        out.result.structured_json.emplace("{\"echo\":\"" + v + "\"}");
        out.provider_id.assign("fixture.echo");

        switch (scenario_.tool) {
        case ToolCase::echo:
            break;
        case ToolCase::bad_encoding:
            out.result.structured_json.reset();
            out.result.value.structured.emplace(
                ir::Json{{"bad", std::string(1, static_cast<char>(0xff))}});
            break;
        case ToolCase::rollback:
        case ToolCase::invalid_context:
        case ToolCase::ack_failure:
            if (scenario_.tool == ToolCase::ack_failure)
                out.result.value.content.assign("preview");
            else
                out.result.value.content.assign(*out.result.structured_json);
            lease::access::make_rw(out.full_publication)
                .assign(bind<&FixtureToolPort::published>());
            if (scenario_.tool == ToolCase::invalid_context)
                out.contexts.push_back({"body", "context", "[]", {}});
            break;
        case ToolCase::acknowledge:
            break;
        }
        if (scenario_.tool != ToolCase::echo) {
            if (scenario_.tool != ToolCase::acknowledge) {
                lease::access::make_rw(out.commit_delivery)
                    .assign(bind<&FixtureToolPort::commit>());
                lease::access::make_rw(out.abort_delivery).assign(bind<&FixtureToolPort::abort>());
            }
            lease::access::make_rw(out.acknowledge)
                .assign([ack = bind<&FixtureToolPort::acknowledge>(), call = req.call_id] {
                    return ack(call);
                });
        }
        return out;
    }
    bool released_ = false;
    struct PendingTimer {
        uv_timer_t handle{};
        std::function<void()> fire;
    };
    std::vector<std::function<void()>> held_;

    static void reclaim(uv_handle_t* handle) noexcept {
        std::unique_ptr<PendingTimer> timer(static_cast<PendingTimer*>(uv_handle_get_data(handle)));
    }
    n::Enqueue schedule_fire(std::function<void()> cb) noexcept {
        auto timer = n::storage::try_owner<PendingTimer>();
        if (!timer)
            return n::Enqueue::full;
        if (uv_timer_init(loop_, &timer->handle))
            return n::Enqueue::full;
        lease::access::make_rw(timer->fire).assign(transfer::move(cb));
        // The close callback owns this allocation from here, even if start fails.
        auto* pending = timer.release();
        auto* handle = &pending->handle;
        uv_handle_set_data(n::interop::uv_handle(handle), pending);
        if (uv_timer_start(
                handle,
                [](uv_timer_t* active) {
                    auto* pending = static_cast<PendingTimer*>(
                        uv_handle_get_data(n::interop::uv_handle(active)));
                    auto fire = std::exchange(pending->fire, {});
                    uv_close(n::interop::uv_handle(active), reclaim);
                    fire();
                },
                scenario_.delay_ms, 0) == 0)
            return n::Enqueue::queued;
        uv_close(n::interop::uv_handle(handle), reclaim);
        return n::Enqueue::full;
    }

  public:
    FixtureToolPort(uv_loop_t* loop, ir::ToolBatch tools,
                    lease::access::exclusive_access<ToolLog> log, Scenario scenario)
        : loop_(loop), tools_(transfer::move(tools)), log_(transfer::move(log)),
          scenario_(scenario) {}
    auto release_command() const {
        return bind<&FixtureToolPort::release_held>();
    }
    void release_held() noexcept {
        released_ = true;
        for (auto it = held_.begin(); it != held_.end(); ++it)
            CHECK((schedule_fire(std::exchange(*it, {})) == n::Enqueue::queued));
        held_.clear();
    }

    static n::port::Owner<b::ToolExecutionPort>
    publish(std::unique_ptr<FixtureToolPort> owner) noexcept {
        return ToolPort::take<&FixtureToolPort::execution_>(n::transfer::move(owner));
    }
    n::prompt::ToolGuidance guidance() const {
        return {};
    }
    std::uint64_t parallel_generation(b::ReadToolCall) const noexcept {
        return 0;
    }
    std::size_t source_width(std::string_view) const noexcept {
        return 1;
    }
    void quiesce(std::function<void()> joined) noexcept {
        if (joined)
            joined();
    }
    ir::ToolBatch frozen_tools() const noexcept {
        return tools_;
    }
    bool begin_turn(std::string turn_id, std::optional<n::channel::UserRoute> route,
                    n::channel::TaskDestinations) noexcept {
        if (route && route->scope == "denied")
            return false;
        if (turn_id.starts_with("package:"))
            CHECK(route && route->scope == "initiating-scope" &&
                  route->reply_target == "private-destination");
        log_->tool_began.push_back(transfer::move(turn_id));
        return true;
    }
    void seal_batch(std::string turn_id) noexcept {
        log_->tool_sealed.push_back(turn_id);
    }
    void interrupt_turn(std::string turn_id) noexcept {
        log_->tool_interrupted.push_back(turn_id);
    }
    void end_turn(std::string turn_id) noexcept {
        log_->tool_ended.push_back(turn_id);
    }

    n::Enqueue submit_call(b::ToolCallRequest request,
                           std::function<void(b::ToolCallOutcome)> finish) noexcept {
        log_->tool_calls.push_back(request);
        b::ToolCallOutcome outcome = echo(transfer::move(request));
        // Force every physical delivery onto another loop iteration. The refusal,
        // invalid-context, ACK failure and interruption fixtures must still drain.
        if (auto* result = std::get_if<b::ToolCallResult>(&outcome);
            result && (result->commit_delivery || result->abort_delivery || result->acknowledge)) {
            lease::access::make_rw(result->physical_delivery)
                .assign([schedule = bind<&FixtureToolPort::schedule_fire>(),
                         commit = std::exchange(result->commit_delivery, {}),
                         abort = std::exchange(result->abort_delivery, {}),
                         ack = std::exchange(result->acknowledge, {})](
                            b::ToolFacetDeliveryAction action, b::DeliveryDone done) {
                    auto invoke = action == b::ToolFacetDeliveryAction::commit  ? commit
                                  : action == b::ToolFacetDeliveryAction::abort ? abort
                                                                                : ack;
                    CHECK((schedule([invoke = transfer::move(invoke), done = transfer::move(done)] {
                               done(!invoke || invoke());
                           }) == n::Enqueue::queued));
                });
        }
        auto cb =
            n::ff_static::bind_once([](auto resume, auto value) { resume(transfer::move(value)); },
                                    transfer::move(finish), transfer::move(outcome));
        if (scenario_.injection != Injection::none && !released_) {
            held_.push_back(transfer::move(cb));
            return n::Enqueue::queued;
        }
        return schedule_fire(transfer::move(cb));
    }
};

struct TextLog {
    std::vector<b::DialogueTextDelivery> outbox;
    std::vector<b::DialogueTextDelivery> previews, tool_messages;
    std::vector<b::DialogueTextDiagnostic> diagnostics;
    std::vector<b::DialogueTextSettlement> settlements;
};
struct ScenarioResult : ToolLog, TextLog {
    std::vector<std::string> topics;
    std::vector<std::pair<std::string, n::TraceOp>> submitted;
};
struct TestTrace final {
    n::ResidentSlot<n::Observer, TestTrace> observer_slot{this};
    // One publication per expected turn. The producer owns the index and
    // only the Jacquard notification crosses to the fixture thread.
    std::array<n::detail::Notification, 4> releases;
    std::size_t released{};
    std::optional<lease::access::exclusive_access<n::Resident, lease::access::shared>> sender;
    std::optional<std::function<void()>> release;
    std::vector<std::pair<std::string, n::TraceOp>> submitted;
    Injection injection;
    bool injected{};
    explicit TestTrace(Injection mode) : injection(mode) {}
    void observe(n::Trace value) noexcept {
        if (auto* accepted = std::get_if<n::TraceEvent<n::Mark::batch_accepted, n::TraceEffect>>(
                &value.observation);
            accepted && !injected && injection != Injection::none) {
            injected = true;
            CHECK(sender.has_value());
            if (injection == Injection::interrupt)
                CHECK((*sender)->post(n::Interrupt{accepted->subject.ticket.owner}) ==
                      n::Enqueue::queued);
            else
                CHECK(((*sender)->post(n::UserInput{"interject-1",
                                                    std::string{"extra user clarification"},
                                                    "binding-1"}) == n::Enqueue::queued));
        }
        if (injection == Injection::interject) {
            if (auto* queued =
                    std::get_if<n::TraceEvent<n::Mark::queued_user, std::monostate, std::string>>(
                        &value.observation);
                queued && queued->status == "interject-1") {
                CHECK(release.has_value());
                (*release)();
            }
        }
        if (injection == Injection::interrupt &&
            std::holds_alternative<n::TraceEvent<n::Mark::stop_latched, n::Lease>>(
                value.observation)) {
            CHECK(release.has_value());
            (*release)();
        }
        std::visit(
            [this](auto event) {
                using Event = decltype(event);
                if constexpr (Event::mark == n::Mark::effect_submitted)
                    submitted.emplace_back(event.subject.ticket.owner.turn_id, event.subject.op);
                else if constexpr (Event::mark == n::Mark::released) {
                    CHECK(released < releases.size());
                    releases[released++].notify();
                }
            },
            transfer::move(value).observation);
    }
    void await_release(unsigned count) const {
        CHECK(count && count <= releases.size());
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (!releases[count - 1].sent() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(releases[count - 1].sent());
    }
};
constexpr char observation_id[] = "package:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa:completed";
struct TestSink final {
    bool taken{};
    std::optional<b::ObservationOpening> take_observation(n::BackgroundInput input) noexcept {
        if (input.turn_id == observation_id && input.reference == 40)
            return b::ObservationOpening{
                "denied-binding", "not admitted",
                n::channel::UserRoute{"fixture", "local", "private-destination", "denied", {}}};
        if (input.turn_id != observation_id || input.reference != 42 || std::exchange(taken, true))
            return {};
        return b::ObservationOpening{
            "original-binding", "Background package result for demo",
            n::channel::UserRoute{
                "fixture", "local", "private-destination", "initiating-scope", {}}};
    }
    void interject(std::string_view, std::string_view message, b::InterjectionAccess) noexcept {
        CHECK(message != observation_id);
    }
    lease::access::exclusive_access<TextLog> result;
    explicit TestSink(decltype(result) log) : result(transfer::move(log)) {}
    b::OpeningContext take_opening_context(std::string_view, std::string_view) noexcept {
        return {n::channel::UserRoute{"fixture", "local", "{}", "scope-a", {}}, {}, {}};
    }
    n::Reply::Result enqueue(b::DialogueTextDelivery delivery) noexcept {
        auto id = "local-" + delivery.message;
        result->outbox.push_back(transfer::move(delivery));
        return n::OutboxAccepted{transfer::move(id)};
    }
    bool finish_tool_message(b::DialogueTextDelivery delivery) noexcept {
        result->tool_messages.push_back(transfer::move(delivery));
        return true;
    }
    void preview(b::DialogueTextDelivery delivery) noexcept {
        result->previews.push_back(transfer::move(delivery));
    }
    void diagnose(b::DialogueTextDiagnostic value) noexcept {
        result->diagnostics.push_back(transfer::move(value));
    }
    void settled(b::DialogueTextSettlement value) noexcept {
        result->settlements.push_back(transfer::move(value));
    }
};

struct EventFrames {
    std::vector<ir::Json> frames;
    n::LoopCommands<EventFrames> ingress{lease::access::make_rw(*this)};
    bool record(std::string wire) {
        auto frame = ir::Json::parse(wire, nullptr, false);
        CHECK(frame.is_object());
        frames.push_back(transfer::move(frame));
        return true;
    }
    auto callback() const {
        return [p = ingress.port()](std::string wire) {
            return p->call<&EventFrames::record>(transfer::move(wire));
        };
    }
};
struct TopicLog {
    std::vector<std::string> topics;
    n::LoopCommands<TopicLog> ingress{lease::access::make_rw(*this)};
    bool record(std::string wire) {
        auto frame = ir::Json::parse(wire, nullptr, false);
        topics.push_back(frame.at("topic").get<std::string>());
        if (topics.back() == "turn.end")
            CHECK(frame.at("state").at("turns").empty());
        return true;
    }
    auto callback() const {
        return [p = ingress.port()](std::string wire) {
            return p->call<&TopicLog::record>(transfer::move(wire));
        };
    }
};
struct Service final {
    n::ResidentSlot<n::LoopService, Service> service_slot{this};
    Scenario scenario;
    TestTrace trace;
    TopicLog log;
    ToolLog tools;
    TextLog text;
    b::DialogueTextEffects port;
    std::string root, lib_dir, url;
    std::optional<b::DialogueClose> closure;
    Service(std::string lib, std::string dir, std::string server, Scenario options)
        : scenario(options), trace(options.injection), root(transfer::move(dir)),
          lib_dir(transfer::move(lib)), url(transfer::move(server)) {}
    bool attach(uv_loop_s* loop) noexcept {
        auto key = p::runtime_key::resolve(root, p::runtime_key::Policy::create_if_pristine);
        CHECK(key.failure.ok() && key.key);
        auto owner = std::make_unique<b::DialogueOwner>(root, transfer::move(key).key.value(),
                                                        descriptors(), 4);
        auto step = owner->start();
        while (auto* wait = std::get_if<b::DialogueWait>(&step)) {
            CHECK(wait_fd(wait->fd) == 0);
            auto next = owner->advance(wait->ticket);
            lease::access::make_rw(step).assign(transfer::move(next));
        }
        CHECK(std::holds_alternative<b::DialogueStarted>(step));
        auto generation = configure_owner(owner.get(), make_mount(lib_dir, url));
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
        bool tools_enabled = scenario.tools_enabled;
        ir::Policy surface_policy;
        surface_policy.tool_choice.assign(tools_enabled ? "auto" : "none");
        b::DialogueTextRecipe recipe{transfer::move(policy),
                                     {transfer::move(surface_policy), "", "pal:resident", "", ""},
                                     {0, 0, 0, 16, 0, 0, false, false, false, true},
                                     {{{"identity", "system", "", "", 0, 0, true, false, false},
                                       {"private.identity", "", false, false},
                                       std::string{"native tool prompt"},
                                       {}}},
                                     {{{"identity", "system", "", "", 0, 0, true, false, false},
                                       {"private.identity", "", false, false},
                                       std::nullopt,
                                       {}}},
                                     5000,
                                     false,
                                     5000,
                                     "UTC",
                                     false,
                                     tools_enabled ? make_echo_tools() : ir::ToolBatch{},
                                     tools_enabled};
        CHECK((port.attach(loop, transfer::move(owner), transfer::move(recipe),
                           b::fixture::text_sink<TestSink>(lease::access::make_rw(text)))));
        if (tools_enabled) {
            auto tp = std::make_unique<FixtureToolPort>(loop, make_echo_tools(),
                                                        lease::access::make_rw(tools), scenario);
            trace.release.emplace(tp->release_command());
            CHECK(port.bind_tool_port(FixtureToolPort::publish(n::transfer::move(tp))));
        }
        return true;
    }

    void shutdown() noexcept {
        trace.release.reset();
        closure.emplace(port.detach());
    }
};
ScenarioResult run_scenario(std::string lib_dir, std::string root, std::string server_url,
                            Scenario scenario) {
    Service service(transfer::move(lib_dir), transfer::move(root), transfer::move(server_url),
                    scenario);
    auto subscription = service.port.subscribe_core_events(service.log.callback());
    auto resident = take<std::unique_ptr<n::Resident>>(
        n::Resident::create({16, 32, 2}, {service.port.bind_effects(),
                                          service.trace.observer_slot.bind_observer(),
                                          {},
                                          service.service_slot.bind_service()}),
        std::source_location::current());
    CHECK(bool(resident));
    if (scenario.injection != Injection::none)
        service.trace.sender.emplace(lease::access::make_rw<lease::access::shared>(*resident));
    if (scenario.observation) {
        for (unsigned i = 0; i < 4; ++i) {
            auto receive = ::pal::native_v1::ReceiptSink<n::BackgroundReceipt>{
                [expected = i == 2](n::BackgroundReceipt receipt) noexcept {
                    if (auto* started = std::get_if<n::BackgroundAdmitted>(&receipt)) {
                        CHECK(started->owner.turn_id == observation_id &&
                              started->owner.kind == n::TurnKind::background);
                        return;
                    }
                    auto* ended = std::get_if<n::BackgroundEnded>(&receipt);
                    CHECK(ended && ended->owner.turn_id == observation_id &&
                          ended->close.has_value() == expected);
                    if (expected)
                        CHECK(ended->exit == n::ExitKind::completed &&
                              ended->close->memory == n::MemoryStatus::closed &&
                              ended->close->checkpoint == n::ClosePoint::saved);
                    else
                        CHECK(ended->exit == n::ExitKind::aborted);
                }};
            CHECK((resident->post(n::BackgroundOffer{{observation_id, i < 2 ? 40u + i : 42u},
                                                     transfer::move(receive)}) ==
                   n::Enqueue::queued));
            service.trace.await_release(i + 1);
        }
    } else {
        CHECK((resident->post(n::UserInput{"turn-1", std::string{"run tools please"},
                                           "binding-1"}) == n::Enqueue::queued));
        service.trace.await_release(1);
    }
    auto drain = resident->stop_and_join();
    CHECK(drain.clean && drain.unresolved.empty() && !drain.terminal_close);
    CHECK(service.closure && service.closure->closed);
    service.trace.sender.reset();
    service.port.unsubscribe_core_events(subscription);
    ScenarioResult out{std::exchange(service.tools, {}), std::exchange(service.text, {}),
                       std::exchange(service.log.topics, {}),
                       std::exchange(service.trace.submitted, {})};
    CHECK(out.topics.front() == "runtime.snapshot");
    CHECK((std::count(out.topics.begin(), out.topics.end(), "turn.start") ==
           std::count(out.topics.begin(), out.topics.end(), "turn.end")));

    return out;
}

std::string make_temp_dir(std::string suffix) {
    auto dir = std::filesystem::temp_directory_path() /
               ("pal-native-tool-loop-" + suffix + "-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    CHECK(!ec);
    return dir.string();
}

void cleanup_dir(std::string dir) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_multi_round_and_restore(std::string lib_dir) {
    auto dir = make_temp_dir("multi-round");

    LoopbackModelServer server([](unsigned round, std::string body) {
        auto parsed = ir::parse_json(body);
        CHECK(std::holds_alternative<ir::Json>(parsed));
        auto doc = std::get<ir::Json>(transfer::move(parsed));
        CHECK(doc.contains("tools") && doc["tools"].is_array() && doc["tools"].size() == 1);
        CHECK(doc["tools"][0]["function"]["name"] == "echo_tool");
        if (round == 1) {
            return completion_tools_json(
                "cmpl-1", "Checking two values...",
                {{"call_1", R"({"v":"alpha"})"}, {"call_2", R"({"v":"beta"})"}});
        }
        // Round 2 must include assistant tool_calls and both tool result messages!
        bool saw_alpha = false, saw_beta = false;
        for (auto msg : doc["messages"]) {
            if (msg.is_object() && msg.contains("role") && msg["role"].is_string() &&
                msg["role"] == "tool") {
                auto dumped = msg.dump();
                if (dumped.find("echo:alpha") != std::string::npos &&
                    dumped.find("call_1") != std::string::npos)
                    saw_alpha = true;
                if (dumped.find("echo:beta") != std::string::npos &&
                    dumped.find("call_2") != std::string::npos)
                    saw_beta = true;
            }
        }
        CHECK(saw_alpha && saw_beta);
        return completion_text_json("cmpl-2", "Combined alpha and beta.");
    });

    auto res = run_scenario(lib_dir, dir, server.url(), {.tool = ToolCase::acknowledge});
    auto round = server.finish();
    CHECK((res.topics == std::vector<std::string>{"runtime.snapshot", "turn.start",
                                                  "turn.tool_call_before", "turn.tool_call_after",
                                                  "turn.tool_result_committed",
                                                  "turn.tool_call_before", "turn.tool_call_after",
                                                  "turn.tool_result_committed", "turn.end"}));
    if (round != 2) {
        std::cerr << "round=" << round << " tool_calls=" << res.tool_calls.size()
                  << " diags=" << res.diagnostics.size() << " submitted=" << res.submitted.size()
                  << "\n";
        for (auto d : res.diagnostics)
            std::cerr << "  diag domain=" << int(d.domain) << " kind=" << int(d.kind)
                      << " msg=" << d.diagnostic << "\n";
        for (auto [t, op] : res.submitted)
            std::cerr << "  op=" << int(op) << "\n";
    }
    CHECK(round == 2);
    CHECK(res.tool_calls.size() == 2);
    CHECK(res.tool_calls[0].call_id == "call_1" && res.tool_calls[0].position.index == 0 &&
          res.tool_calls[0].position.count == 2);
    CHECK(res.tool_calls[1].call_id == "call_2" && res.tool_calls[1].position.index == 1 &&
          res.tool_calls[1].position.count == 2);
    CHECK((res.acknowledgments == std::vector<std::string>{"call_1", "call_2"}));
    CHECK(res.previews.empty() && res.tool_messages.size() == 1 &&
          res.tool_messages[0].text == "Checking two values...");
    CHECK(res.outbox.size() == 1 && res.outbox[0].text == "Combined alpha and beta.");
    CHECK(res.tool_began.size() == 1 && res.tool_sealed.size() == 1 && res.tool_ended.size() == 1);
    // Cold restore must cleanly restore the persisted multi-round tool turn!
    auto restored = b::read_cold_restore(dir, descriptors());
    CHECK(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
          restored.memory->records->index().keys.size() == 1);
    cleanup_dir(dir);
}

void test_background(std::string lib_dir) {
    auto dir = make_temp_dir("background");

    LoopbackModelServer server([](unsigned round, std::string body) {
        CHECK(body.find("Background package result for demo") != body.npos);
        for (auto private_value :
             {"original-binding", "private-destination", "initiating-scope", "run tools please"})
            CHECK(body.find(private_value) == body.npos);
        if (round == 1)
            return completion_tools_json("observation-1", "", {{"call_bg", R"({"v":"verify"})"}});
        CHECK(body.find("echo:verify") != body.npos);
        return completion_text_json("observation-2", "Package verified.");
    });
    auto res = run_scenario(lib_dir, dir, server.url(), {.delay_ms = 1, .observation = true});
    auto round = server.finish();
    CHECK(round == 2 && res.tool_calls.size() == 1 && res.tool_began.size() == 1 &&
          res.tool_ended.size() == 1);
    CHECK(res.outbox.size() == 1 && res.outbox[0].binding == "original-binding" &&
          res.outbox[0].message == observation_id && res.outbox[0].text == "Package verified.");
    CHECK(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::completed);
    auto restored = b::read_cold_restore(dir, descriptors());
    CHECK(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
          restored.memory->records->index().keys.size() == 1);
    auto key = restored.memory->records->lookup(observation_id);
    auto series =
        take<h::MessageSeries>(restored.memory->records->read_messages(observation_id, key.token),
                               std::source_location::current());
    CHECK(series && !series->empty());
    auto opening = series->front();
    CHECK(opening->message_id == observation_id &&
          opening->semantic_kind == "runtime_context_artifact" && opening->role == ir::Role::user);
    CHECK(std::holds_alternative<std::monostate>(opening->owner.conversation.origin));
    CHECK(std::get<ir::Text>(opening->parts.at(0)).text == "Background package result for demo");
    cleanup_dir(dir);
}
struct SideProbe {
    b::DialogueOwner owner;
    std::uint64_t generation{};
    std::string stamp = "2026-12-17T00:00:00+00:00";
    SideProbe(std::string dir, auto key)
        : owner(transfer::move(dir), transfer::move(key), descriptors(), 4) {}
    auto await(b::DialogueStep step) {
        while (auto* wait = std::get_if<b::DialogueWait>(&step)) {
            CHECK(wait_fd(wait->fd) == 0);
            auto next = owner.advance(wait->ticket);
            lease::access::make_rw(step).assign(transfer::move(next));
        }
        if (auto* fault = std::get_if<b::DialogueFault>(&step))
            std::cerr << "side round fixture dialogue fault " << static_cast<int>(fault->code)
                      << '\n';
        return step;
    }
    auto spec(std::string id, std::string text, bool side) {
        auto epoch = take<pr::EpochObservation>(side ? owner.side_epoch() : owner.epoch(),
                                                std::source_location::current());
        auto body = epoch.cold() ? std::optional<std::string>{"native tool prompt"} : std::nullopt;
        std::vector<pr::EpochContribution> contrib{
            {{"identity", "system", "", "", 0, 0, true, false, false},
             {"private.identity", "", false, false},
             transfer::move(body),
             {}}};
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
        ir::Policy surface;
        surface.tool_choice.assign(side ? "none" : "auto");
        b::DialogueInput result{id,
                                id + "-user",
                                transfer::move(text),
                                stamp,
                                id + "-assistant",
                                "private-continuity",
                                transfer::move(epoch),
                                transfer::move(contrib),
                                pr::RuntimePlacement::history,
                                transfer::move(policy),
                                {transfer::move(surface), "", "pal:resident", "", ""},
                                {0, 0, 0, 16, 0, 0, false, false, false, true},
                                5000,
                                false};
        result.transient = side;
        result.tools_enabled = !side;
        if (!side)
            lease::access::make_rw(result.frozen_tools).assign(make_echo_tools());
        return result;
    }
    auto side(std::string tag) {
        return owner.begin(spec(tag, tag, true));
    };
    auto check_side(b::DialogueStep step, std::string_view text) {
        auto result =
            take<b::DialogueTurn>(await(transfer::move(step)), std::source_location::current());
        CHECK(result.transient && result.joined && result.response && !result.failure &&
              !result.memory_closed && !result.checkpoint);
        CHECK(std::get<ir::Text>(result.response->message.parts.front()).text == text);
    }
    auto response(b::DialogueTicket ticket) {
        auto prepared = take<b::DialoguePrepared>(await(owner.preflight(ticket)),
                                                  std::source_location::current());
        return take<b::DialogueDraft>(await(owner.submit(prepared.ticket)),
                                      std::source_location::current());
    }
    auto tool_result(b::DialogueDraft draft, std::string call, std::string value) {
        auto batch = take<b::DialogueAcceptedBatch>(owner.accept(draft.ticket),
                                                    std::source_location::current());
        ir::AuthoredToolResult result;
        result.value.call_id.assign(call);
        result.value.name.assign("echo_tool");
        result.value.content.assign(transfer::move(value));
        result.value.ok = true;
        result.value.status.assign("ok");
        auto point = take<b::DialogueToolRecorded>(
            owner.record_tool_result(batch.ticket, transfer::move(call), transfer::move(result),
                                     stamp),
            std::source_location::current());
        CHECK(point.remaining == 0);
        return point.ticket;
    }
    bool last_queued = false;
    auto seal(b::DialogueTicket ticket) {
        auto sealed = take<b::DialogueCloseReady>(await(owner.seal_round(ticket)),
                                                  std::source_location::current());
        CHECK(sealed.round_point &&
              (std::holds_alternative<b::DialogueCheckpoint>(*sealed.round_point) ||
               std::holds_alternative<b::DialogueRoundQueued>(*sealed.round_point)));
        last_queued = std::holds_alternative<b::DialogueRoundQueued>(*sealed.round_point);
        return sealed.ticket;
    }

    void verify(std::string db_path, std::string lib_dir, std::string url) {
        take<b::DialogueStarted>(await(owner.start()), std::source_location::current());
        generation = configure_owner(&owner, make_mount(lib_dir, url));
        auto setting = take<b::DialogueControlReceipt>(
            await(owner.control(m::settings::Configure{db_path})), std::source_location::current());
        CHECK(bool(take<m::settings::Reply>(transfer::move(setting).value,
                                            std::source_location::current())));

        auto observed = take<b::DialogueControlReceipt>(
            await(owner.control(m::HostCatalogueSettingsQuery{generation, false, stamp})),
            std::source_location::current());
        CHECK(take<m::HostCatalogueSettingsReceipt>(transfer::move(observed).value,
                                                    std::source_location::current())
                  .code == m::HostCatalogCode::ok);

        auto opened = take<b::DialogueOpened>(owner.begin(spec("main", "main-only-input", false)),
                                              std::source_location::current());
        auto admitted = take<b::DialogueOpened>(await(owner.checkpoint_opening(opened.ticket)),
                                                std::source_location::current());
        auto first_result = tool_result(response(admitted.ticket), "call_one", "sealed-one");
        check_side(side("side-before-seal"), "before");
        auto first = seal(first_result);
        CHECK(last_queued);
        CHECK((take<b::DialogueClarified>(
                   owner.clarify(first, {{"main-followup", "main-followup-in-R", stamp}}, stamp),
                   std::source_location::current())
                   .changed));
        auto pinned = side("side-pinned-one");
        CHECK(std::holds_alternative<b::DialogueWait>(pinned));
        auto second = seal(tool_result(response(first), "call_two", "sealed-two"));
        check_side(transfer::move(pinned), "snapshot OK");
        check_side(side("side-fresh-two"), "snapshot OK");
        auto accepted = take<b::DialogueCloseReady>(owner.accept(response(second).ticket),
                                                    std::source_location::current());
        auto final = seal(accepted.ticket);
        CHECK(!last_queued);
        check_side(side("side-final-seal"), "snapshot OK");
        auto closed =
            take<b::DialogueTurn>(await(owner.close_turn(final)), std::source_location::current());
        CHECK(closed.memory_closed && closed.checkpoint && !closed.failure);
        check_side(side("side-after-close"), "snapshot OK");
        CHECK(owner.close().closed);
    }
};
struct SideWire {
    ir::Json first_main_prefix;
    std::string operator()(unsigned, std::string body) {
        auto const has = [body = std::string_view(body)](std::string_view value) {
            return body.find(value) != body.npos;
        };
        if (has("side-before-seal")) {
            CHECK(!has("main-only-input") && !has("sealed-one"));
            return completion_text_json("side-before", "before");
        }
        if (has("side-pinned-one") || has("side-fresh-two") || has("side-after-close") ||
            has("side-final-seal")) {
            CHECK(has("main-only-input") && has("sealed-one") && !has("side-before-seal"));
            const bool past_first = !has("side-pinned-one");
            const bool terminal = has("side-after-close") || has("side-final-seal");
            CHECK(has("sealed-two") == past_first && has("main-followup-in-R") == past_first &&
                  has("main-terminal-answer") == terminal);
            auto wire = ir::Json::parse(body);
            if (!past_first) {
                auto side_prefix = wire.at("messages");
                side_prefix.erase(side_prefix.size() - 1);
                CHECK(side_prefix.dump() == first_main_prefix.dump());
            }
            int input = 0, one = 0, two = 0, final = 0;
            for (auto msg : wire.at("messages")) {
                auto bytes = msg.dump();
                if (msg.at("role") == "user")
                    input += bytes.find("main-only-input") != bytes.npos;
                if (msg.at("role") == "tool") {
                    one += bytes.find("sealed-one") != bytes.npos;
                    two += bytes.find("sealed-two") != bytes.npos;
                }
                if (msg.at("role") == "assistant")
                    final += bytes.find("main-terminal-answer") != bytes.npos;
            }
            CHECK(input == 1 && one == 1 && two == int(past_first) && final == int(terminal));
            return completion_text_json("side-answer", "snapshot OK");
        }
        CHECK(has("main-only-input") && !has("side-pinned-one") && !has("side-fresh-two"));
        if (has("sealed-two"))
            return completion_text_json("main-final", "main-terminal-answer");
        if (has("sealed-one")) {
            CHECK(has("main-followup-in-R"));
            wire_json::replace(&first_main_prefix, ir::Json::parse(body).at("messages"));
            first_main_prefix.erase(first_main_prefix.size() - 1);
            return completion_tools_json("main-two", "", {{"call_two", R"({"v":"second"})"}});
        }
        return completion_tools_json("main-one", "", {{"call_one", R"({"v":"first"})"}});
    }
};
void test_side_sealed_round(std::string lib_dir) {
    auto dir = make_temp_dir("side-round");
    // Assert on actual provider wire, not only the semantic projection.
    LoopbackModelServer server(SideWire{});
    const auto db_path = dir + "/settings.sqlite";
    sqlite3* db = nullptr;
    CHECK((sqlite3_open(db_path.c_str(), &db) == SQLITE_OK));
    CHECK((
        sqlite3_exec(
            db,
            "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,"
            "setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);"
            "INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','endpoint','initial');"
            "INSERT INTO pal_runtime_settings VALUES('think_level:endpoint','off','initial');",
            nullptr, nullptr, nullptr) == SQLITE_OK));
    CHECK(sqlite3_close(db) == SQLITE_OK);
    auto key = p::runtime_key::resolve(dir, p::runtime_key::Policy::create_if_pristine);
    CHECK(key.failure.ok() && key.key);
    SideProbe{dir, transfer::move(key).key.value()}.verify(db_path, lib_dir, server.url());
    cleanup_dir(dir);
}

void test_interject_between_rounds(std::string lib_dir) {
    auto dir = make_temp_dir("interject");

    LoopbackModelServer server([](unsigned round, std::string body) {
        if (round == 1)
            return completion_tools_json("cmpl-i1", "", {{"call_i1", R"({"v":"step1"})"}});
        CHECK(body.find("extra user clarification") != std::string::npos);
        return completion_text_json("cmpl-i2", "Got your clarification.");
    });

    auto res = run_scenario(lib_dir, dir, server.url(),
                            {.injection = Injection::interject, .delay_ms = 1});
    auto round = server.finish();
    if (round != 2) {
        std::cerr << "interject debug: round=" << round << " diags=" << res.diagnostics.size()
                  << "\n";
        for (auto d : res.diagnostics)
            std::cerr << "  diag: " << d.diagnostic << "\n";
    }
    CHECK(round == 2);

    CHECK(res.diagnostics.empty());
    CHECK(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::completed);
    CHECK(res.outbox.size() == 1 && res.outbox[0].text == "Got your clarification.");
    cleanup_dir(dir);
}

void test_stagnation_triggers_finalization_and_fallback(std::string lib_dir) {
    auto dir = make_temp_dir("stagnation");

    LoopbackModelServer server([](unsigned round, std::string body) {
        if (round <= 3) {
            return completion_tools_json("cmpl-s" + std::to_string(round), "",
                                         {{"call_s" + std::to_string(round), R"({"v":"same"})"}});
        }
        // Round 4 is finalization mode: wire must KEEP tools (prompt cache stability)
        // AND carry the finalization directive!
        auto parsed = ir::parse_json(body);
        CHECK(std::holds_alternative<ir::Json>(parsed));
        auto doc = std::get<ir::Json>(transfer::move(parsed));
        CHECK(doc.contains("tools") && doc["tools"].is_array() && doc["tools"].size() == 1);
        CHECK(body.find("Tool execution has been terminated.") != std::string::npos);
        // Obstinately emit another tool call during finalization -> must NOT execute, must emit fallback!
        return completion_tools_json("cmpl-s4", "", {{"call_s4", R"({"v":"same"})"}});
    });

    auto res = run_scenario(lib_dir, dir, server.url(), {});
    auto round = server.finish();
    CHECK(round == 4);
    CHECK(res.tool_calls.size() == 3); // 4th call MUST NOT execute!

    CHECK(res.outbox.size() == 1);
    CHECK(res.outbox[0].text.find("I stopped the tool loop to avoid getting stuck.") !=
          std::string::npos);
    cleanup_dir(dir);
}

void test_invalid_result_encoding(std::string lib_dir) {
    auto dir = make_temp_dir("invalid-result");
    LoopbackModelServer server([](unsigned, std::string) {
        return completion_tools_json("cmpl-wire", "", {{"call_wire", R"({"v":"bad"})"}});
    });
    auto res = run_scenario(lib_dir, dir, server.url(), {.tool = ToolCase::bad_encoding});
    CHECK(!res.committed && res.aborted && res.acknowledgments.empty());
    CHECK(res.outbox.empty() && res.tool_calls.size() == 1);
    CHECK(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::aborted);
    cleanup_dir(dir);
}
void test_post_commit_failure(std::string lib_dir) {
    for (bool invalid_context : {true, false}) {
        auto dir = make_temp_dir("post-commit");
        LoopbackModelServer server([](unsigned, std::string) {
            return completion_tools_json("cmpl-post", "", {{"call_post", R"({"v":"published"})"}});
        });
        auto res = run_scenario(
            lib_dir, dir, server.url(),
            {.tool = invalid_context ? ToolCase::invalid_context : ToolCase::ack_failure});
        CHECK(res.committed && !res.aborted &&
              res.acknowledgments == std::vector<std::string>{"call_post"} &&
              res.whole == unsigned(invalid_context));
        CHECK(
            (std::count(res.topics.begin(), res.topics.end(), "turn.tool_result_committed") == 1));
        CHECK(res.outbox.empty() && res.tool_calls.size() == 1);
        CHECK(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::aborted);
        cleanup_dir(dir);
    }
}
void test_delivery_commit_rollback(std::string lib_dir) {
    auto dir = make_temp_dir("rollback");
    LoopbackModelServer server([](unsigned, std::string) {
        return completion_tools_json("cmpl-r1", "", {{"call_rb", R"({"v":"failcommit"})"}});
    });

    auto res = run_scenario(lib_dir, dir, server.url(), {.tool = ToolCase::rollback});
    CHECK(res.committed && res.aborted && res.acknowledgments.empty() && !res.whole);
    CHECK((std::count(res.topics.begin(), res.topics.end(), "turn.tool_result_committed") == 0));
    CHECK(res.outbox.empty());
    CHECK(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::aborted);
    // L1 must have rolled back the tool result cleanly before closing!
    auto restored = b::read_cold_restore(dir, descriptors());
    CHECK(restored.code == b::ColdRestoreCode::prepared && restored.memory);
    cleanup_dir(dir);
}

void test_interrupt_drains_accepted_batch(std::string lib_dir) {
    auto dir = make_temp_dir("interrupt");

    LoopbackModelServer server([](unsigned, std::string) {
        return completion_tools_json(
            "cmpl-int1", "", {{"call_int1", R"({"v":"one"})"}, {"call_int2", R"({"v":"two"})"}});
    });

    auto res = run_scenario(lib_dir, dir, server.url(),
                            {.injection = Injection::interrupt, .delay_ms = 1});
    auto round = server.finish();
    CHECK(round == 1);                 // No Round 2 generation after stop_latched!
    CHECK(res.tool_calls.size() == 2); // Accepted batch MUST finish ALL calls!
    CHECK(res.tool_interrupted.size() == 1);
    CHECK(res.tool_sealed.size() == 1);
    CHECK(res.outbox.empty());
    CHECK(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::interrupted);
    cleanup_dir(dir);
}

void test_text_only_still_refuses_tool_calls(std::string lib_dir) {
    auto dir = make_temp_dir("text-only-refuse");
    LoopbackModelServer server([](unsigned, std::string) {
        return completion_tools_json("cmpl-t1", "", {{"call_t1", R"({"v":"nope"})"}});
    });

    auto res = run_scenario(lib_dir, dir, server.url(), {.tools_enabled = false});
    CHECK(res.tool_calls.empty());
    CHECK(res.outbox.empty());
    CHECK(!res.diagnostics.empty());
    CHECK(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::aborted);
    cleanup_dir(dir);
}
void test_observation_projection() {
    b::DialogueTextEffects source;
    EventFrames observer;
    auto sink = source.subscribe_core_events(observer.callback());
    source.fire_core_event("turn.start", {{"turn_id", "a"}});
    CHECK(observer.frames.back().at("state").at("turns").size() == 1);
    source.fire_core_event("turn.start", {{"turn_id", "a"}});
    CHECK(observer.frames.size() == 3 && !observer.frames.back().contains("state"));
    source.fire_core_event("turn.start", {{"turn_id", "b"}});
    source.fire_core_event("turn.start", {{"turn_id", "a"}});
    CHECK((observer.frames.back().at("state").at("turns") ==
           ir::Json::array({{{"turn_id", "b"}}, {{"turn_id", "a"}}})));
    source.fire_core_event("turn.tool_call_before",
                           {{"turn_id", "a"}, {"call_id", "new"}, {"round", 4}, {"tool_count", 3}});
    source.fire_core_event("turn.tool_call_after", {{"turn_id", "a"}, {"call_id", "old"}});
    CHECK(observer.frames.back().at("state").at("turns").at(1).at("tool").at("call_id") == "new");
    source.fire_core_event("turn.tool_call_after", {{"turn_id", "a"}, {"call_id", "new"}});
    auto current = observer.frames.back().at("state").at("turns").at(1);
    CHECK(!current.contains("tool") && current.at("round") == 4 && current.at("tool_count") == 3);
    source.fire_core_event("turn.end", {{"turn_id", "a"}});
    CHECK(observer.frames.back().at("state").at("turns").size() == 1);
    source.fire_core_event("turn.end", {{"turn_id", "a"}});
    CHECK(!observer.frames.back().contains("state"));
    source.fire_core_event("failure.started", {{"failure_id", "f"}});
    source.fire_core_event("failure.safe_mode_started", {{"failure_id", "f"}});
    source.fire_core_event("failure.finished", {{"failure_id", "f"}});
    CHECK(observer.frames.back().at("state").at("failures").empty() &&
          observer.frames.back().at("state").at("safe_modes").size() == 1);
    source.unsubscribe_core_events(sink);
    source.fire_core_event("failure.safe_mode_finished", {{"failure_id", "f"}});
    auto count = observer.frames.size();
    auto renewed = source.subscribe_core_events(observer.callback());
    CHECK(renewed != 0 && observer.frames.size() == count + 1 &&
          observer.frames.back().at("event").at("safe_modes").empty());
    CHECK(observer.frames.back().at("event").at("turns").size() == 1 &&
          observer.frames.back().at("event").at("turns").at(0).at("turn_id") == "b");
    source.unsubscribe_core_events(renewed);
}
} // namespace

int main(int argc, char** argv) {
    test_observation_projection();
    CHECK(argc >= 2);
    std::string lib_dir = argv[1];
    {
        b::DialogueTextEffects source;
        TopicLog observer;
        auto sink = source.subscribe_core_events(observer.callback());
        source.fire_core_event("fixture.pulse", {{"n", 1}});
        source.unsubscribe_core_events(sink);
        source.fire_core_event("fixture.pulse", {{"n", 2}});
        CHECK((observer.topics == std::vector<std::string>{"runtime.snapshot", "fixture.pulse"}));
    }
    test_background(lib_dir);
    test_multi_round_and_restore(lib_dir);
    test_interject_between_rounds(lib_dir);
    test_side_sealed_round(lib_dir);
    test_stagnation_triggers_finalization_and_fallback(lib_dir);
    test_delivery_commit_rollback(lib_dir);
    test_post_commit_failure(lib_dir);
    test_invalid_result_encoding(lib_dir);
    test_interrupt_drains_accepted_batch(lib_dir);
    test_text_only_still_refuses_tool_calls(lib_dir);
    std::cout << "native dialogue active tool loop passed (10/10)\n";
    return 0;
}
