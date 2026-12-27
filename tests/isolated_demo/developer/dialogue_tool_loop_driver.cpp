#include <utility>
#include "../../../src/bootstrap/dialogue.hpp"
#include "../../../src/bootstrap/dialogue_effects.hpp"
#include "../../../src/bootstrap/tool_execution_port.hpp"
#include "../../../src/persistence/runtime_key.hpp"
#include "pal_native/resident.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <source_location>
#include <sqlite3.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <uv.h>
#include <vector>

namespace n = pal::native_v1;
namespace b = pal::native_v1::bootstrap;
namespace m = pal::native_v1::model;
namespace p = pal::native_v1::persistence;
namespace pr = pal::native_v1::prompt;
namespace h = pal::native_v1::history;
namespace ir = pal::native_v1::ir;

namespace {
void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << "native dialogue tool loop failed at line " << where.line() << '\n';
        std::abort();
    }
}
template <class T, class V>
T take(V value, std::source_location where = std::source_location::current()) {
    check(std::holds_alternative<T>(value), where);
    return std::get<T>(std::move(value));
}
b::ColdRestoreInput descriptors() {
    return {{"pal:resident", {{"memory", "6", {"6"}, 100}}, p::manifest::Mode::compile, {}, {}},
            {"openai_completion"},
            ""};
}
const std::string kDigest(64, 'b');

// Tiny single-process loopback HTTP/1.1 fixture server (no external network).
class LoopbackModelServer {
    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    std::function<std::string(std::string const&)> handler_;

  public:
    std::vector<std::string> requests;

    explicit LoopbackModelServer(std::function<std::string(std::string const&)> handler)
        : handler_(std::move(handler)) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        check(listen_fd_ >= 0);
        int opt = 1;
        check(::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        check(::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        socklen_t len = sizeof(addr);
        check(::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);
        check(::listen(listen_fd_, 16) == 0);
        thread_ = std::thread([this] { serve(); });
    }
    ~LoopbackModelServer() {
        stop_.store(true, std::memory_order_release);
        if (listen_fd_ >= 0) {
            ::shutdown(listen_fd_, SHUT_RDWR);
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (thread_.joinable())
            thread_.join();
    }
    std::string url() const {
        return "http://127.0.0.1:" + std::to_string(port_) + "/v1";
    }

  private:
    void serve() {
        while (!stop_.load(std::memory_order_acquire)) {
            pollfd pfd{listen_fd_, POLLIN, 0};
            int ready = ::poll(&pfd, 1, 50);
            if (ready <= 0)
                continue;
            int fd = ::accept(listen_fd_, nullptr, nullptr);
            if (fd < 0)
                continue;
            handle_connection(fd);
            ::close(fd);
        }
    }
    void handle_connection(int fd) {
        std::string raw;
        char buf[4096];
        std::size_t header_end = std::string::npos;
        std::size_t content_len = 0;
        bool chunked = false;
        bool sent_continue = false;
        for (;;) {
            pollfd pfd{fd, POLLIN, 0};
            if (::poll(&pfd, 1, 5000) <= 0)
                break;
            ssize_t got = ::recv(fd, buf, sizeof(buf), 0);
            if (got <= 0)
                break;
            raw.append(buf, static_cast<std::size_t>(got));
            if (header_end == std::string::npos) {
                header_end = raw.find("\r\n\r\n");
                if (header_end != std::string::npos) {
                    auto headers = raw.substr(0, header_end);
                    for (char& ch : headers)
                        if (ch >= 'A' && ch <= 'Z')
                            ch = static_cast<char>(ch - 'A' + 'a');
                    if (headers.find("expect: 100-continue") != std::string::npos &&
                        !sent_continue) {
                        constexpr char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
                        (void)::send(fd, cont, sizeof(cont) - 1, MSG_NOSIGNAL);
                        sent_continue = true;
                    }
                    if (headers.find("transfer-encoding: chunked") != std::string::npos)
                        chunked = true;
                    else if (auto pos = headers.find("content-length:"); pos != std::string::npos) {
                        content_len = static_cast<std::size_t>(
                            std::strtoull(headers.c_str() + pos + 15, nullptr, 10));
                    }
                }
            }
            if (header_end != std::string::npos) {
                if (chunked) {
                    if (raw.find("0\r\n\r\n", header_end + 4) != std::string::npos)
                        break;
                } else if (raw.size() >= header_end + 4 + content_len) {
                    break;
                }
            }
        }
        if (header_end == std::string::npos)
            return;
        std::string body;
        if (chunked) {
            std::size_t pos = header_end + 4;
            while (pos < raw.size()) {
                auto crlf = raw.find("\r\n", pos);
                if (crlf == std::string::npos)
                    break;
                auto size_hex = raw.substr(pos, crlf - pos);
                auto chunk_size =
                    static_cast<std::size_t>(std::strtoull(size_hex.c_str(), nullptr, 16));
                pos = crlf + 2;
                if (chunk_size == 0)
                    break;
                if (pos + chunk_size > raw.size())
                    break;
                body.append(raw, pos, chunk_size);
                pos += chunk_size + 2;
            }
        } else {
            body = raw.substr(header_end + 4, content_len);
        }
        requests.push_back(body);
        auto reply_body = handler_(body);
        std::string response =
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
            std::to_string(reply_body.size()) + "\r\n\r\n" + reply_body;
        std::size_t sent = 0;
        while (sent < response.size()) {
            ssize_t n = ::send(fd, response.data() + sent, response.size() - sent, MSG_NOSIGNAL);
            if (n <= 0)
                break;
            sent += static_cast<std::size_t>(n);
        }
    }
};

std::string completion_tools_json(std::string const& id, std::string const& mid_text,
                                  std::vector<std::pair<std::string, std::string>> const& calls) {
    ir::Json tool_calls = ir::Json::array();
    for (auto const& [call_id, args] : calls) {
        tool_calls.push_back({{"id", call_id},
                              {"type", "function"},
                              {"function", {{"name", "echo_tool"}, {"arguments", args}}}});
    }
    ir::Json msg = {{"role", "assistant"}, {"tool_calls", std::move(tool_calls)}};
    if (!mid_text.empty())
        msg["content"] = mid_text;
    else
        msg["content"] = nullptr;
    ir::Json doc = {
        {"id", id},
        {"object", "chat.completion"},
        {"model", "offline"},
        {"choices",
         ir::Json::array(
             {{{"index", 0}, {"message", std::move(msg)}, {"finish_reason", "tool_calls"}}})},
        {"usage", {{"prompt_tokens", 16}, {"completion_tokens", 8}, {"total_tokens", 24}}}};
    return doc.dump();
}

std::string completion_text_json(std::string const& id, std::string const& text) {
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
    def.name = "echo_tool";
    def.description = "Echo value";
    def.input_schema = {{"type", "object"},
                        {"properties", {{"v", {{"type", "string"}}}}},
                        {"required", ir::Json::array({"v"})}};
    return take<ir::ToolBatch>(ir::NativeValues::seal_tools({std::move(def)}));
}

m::MountInput make_mount(std::string const& dir, std::string url) {
    auto root = std::filesystem::path(dir);
    return {(root / "pal_model_openai_completion.so").string(),
            "endpoint",
            "offline",
            std::move(url),
            "openai_completion",
            "scope",
            "{}",
            "",
            {},
            true,
            (root / "pal_model_default_assembly.so").string(),
            (root / "pal_model_common_strategies.so").string()};
}

std::uint64_t configure_owner(b::DialogueOwner& owner, m::MountInput config) {
    m::HostEndpointFacts endpoint{"endpoint", kDigest, "fixture-origin"};
    endpoint.replay_policy = m::replay::Policy{
        {"openai_completion", "endpoint", "offline"},
        endpoint.replay_origin,
        {},
        {},
        {},
        false,
        {},
        m::replay::HistoryAdmission{false, false, false, false, false, false, false, false}};
    endpoint.replay_policy->accepted.insert(endpoint.replay_policy->target);
    endpoint.declared_levels = {"off"};
    endpoint.replay_policy->levels.insert("off");
    endpoint.generation_rules =
        m::HostGenerationRules{64, {}, std::vector<std::string>{"off"}, "off"};
    endpoint.budget_rules = m::HostBudgetRules{8192, 8192, 8192, 8192, false};
    endpoint.recovery_rules = m::HostRecoveryRules{false, 0, 0, 0};
    endpoint.access = {config.assembly_image,
                       {config.endpoint_id, config.model_id, config.base_url, config.shape,
                        "local_provider_auth", "http", "", ""}};
    endpoint.mount.emplace(std::move(config));
    auto configured = take<m::HostCatalogReceipt>(owner.configure({0, {std::move(endpoint)}}));
    check(configured.code == m::HostCatalogCode::ok);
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

// Asynchronous libuv timer-driven ToolExecutionPort for testing real FF suspension/resumption.
class FixtureToolPort final : public b::ToolExecutionPort {
    uv_loop_t* loop_;
    ir::ToolBatch tools_;
    std::function<b::ToolCallOutcome(b::ToolCallRequest const&)> execute_;
    std::uint64_t delay_ms_;
    bool hold_;
    bool released_ = false;
    struct PendingTimer {
        uv_timer_t handle{};
        std::function<void()> fire;
    };
    std::vector<std::function<void()>> held_;

    n::Enqueue schedule_fire(std::function<void()> cb) noexcept {
        auto* pending = new (std::nothrow) PendingTimer{};
        if (!pending)
            return n::Enqueue::full;
        pending->fire = std::move(cb);
        if (uv_timer_init(loop_, &pending->handle) != 0) {
            delete pending;
            return n::Enqueue::full;
        }
        pending->handle.data = pending;
        if (uv_timer_start(
                &pending->handle,
                [](uv_timer_t* handle) {
                    auto* self = static_cast<PendingTimer*>(handle->data);
                    auto callback = std::move(self->fire);
                    uv_close(reinterpret_cast<uv_handle_t*>(handle),
                             [](uv_handle_t* h) { delete static_cast<PendingTimer*>(h->data); });
                    callback();
                },
                delay_ms_, 0) != 0) {
            uv_close(reinterpret_cast<uv_handle_t*>(&pending->handle),
                     [](uv_handle_t* h) { delete static_cast<PendingTimer*>(h->data); });
            return n::Enqueue::full;
        }
        return n::Enqueue::queued;
    }

  public:
    std::vector<b::ToolCallRequest> seen_calls;
    std::vector<std::string> began, sealed, interrupted, ended;

    FixtureToolPort(uv_loop_t* loop, ir::ToolBatch tools,
                    std::function<b::ToolCallOutcome(b::ToolCallRequest const&)> execute,
                    std::uint64_t delay_ms = 2, bool hold = false)
        : loop_(loop), tools_(std::move(tools)), execute_(std::move(execute)), delay_ms_(delay_ms),
          hold_(hold) {}

    void release_held() noexcept {
        released_ = true;
        auto ready = std::move(held_);
        held_.clear();
        for (auto& cb : ready)
            (void)schedule_fire(std::move(cb));
    }

    ir::ToolBatch frozen_tools() const noexcept override {
        return tools_;
    }
    bool begin_turn(std::string turn_id, std::optional<n::channel::UserRoute> route,
                    n::channel::TaskDestinations) noexcept override {
        if (route && route->scope == "denied")
            return false;
        if (turn_id.starts_with("package:"))
            check(route && route->scope == "initiating-scope" &&
                  route->reply_target == "private-destination");
        began.push_back(std::move(turn_id));
        return true;
    }
    void seal_batch(std::string turn_id) noexcept override {
        sealed.push_back(turn_id);
    }
    void interrupt_turn(std::string turn_id) noexcept override {
        interrupted.push_back(turn_id);
    }
    void end_turn(std::string turn_id) noexcept override {
        ended.push_back(turn_id);
    }

    n::Enqueue submit_call(b::ToolCallRequest request,
                           std::function<void(b::ToolCallOutcome)> finish) noexcept override {
        seen_calls.push_back(request);
        auto outcome = execute_(request);
        // Force every physical delivery onto another loop iteration. The refusal,
        // invalid-context, ACK failure and interruption fixtures must still drain.
        if (auto* result = std::get_if<b::ToolCallResult>(&outcome);
            result && (result->commit_delivery || result->abort_delivery || result->acknowledge)) {
            result->physical_delivery =
                [this, commit = std::move(result->commit_delivery),
                 abort = std::move(result->abort_delivery), ack = std::move(result->acknowledge)](
                    b::ToolFacetDeliveryAction action, b::DeliveryDone done) {
                    auto invoke = action == b::ToolFacetDeliveryAction::commit  ? commit
                                  : action == b::ToolFacetDeliveryAction::abort ? abort
                                                                                : ack;
                    check(schedule_fire([invoke = std::move(invoke), done = std::move(done)] {
                              done(!invoke || invoke());
                          }) == n::Enqueue::queued);
                };
        }
        auto cb = [finish = std::move(finish), outcome = std::move(outcome)]() mutable {
            finish(std::move(outcome));
        };
        if (hold_ && !released_) {
            held_.push_back(std::move(cb));
            return n::Enqueue::queued;
        }
        return schedule_fire(std::move(cb));
    }
};

struct ScenarioResult {
    std::vector<std::string> topics;
    std::vector<b::DialogueTextDelivery> outbox;
    std::vector<b::DialogueTextDelivery> previews, tool_messages;
    std::vector<b::DialogueTextDiagnostic> diagnostics;
    std::vector<b::DialogueTextSettlement> settlements;
    std::vector<std::pair<std::string, n::TraceOp>> submitted;
    std::vector<b::ToolCallRequest> tool_calls;
    std::vector<std::string> tool_began, tool_sealed, tool_interrupted, tool_ended;
};

struct TestTrace final : n::Observer {
    std::atomic<unsigned> releases{0};
    std::vector<std::pair<std::string, n::TraceOp>> submitted;
    std::function<void(n::Trace const&)> on_trace;
    void observe(n::Trace value) noexcept override {
        if (on_trace)
            on_trace(value);
        std::visit(
            [&](auto const& event) {
                using Event = std::decay_t<decltype(event)>;
                if constexpr (Event::mark == n::Mark::effect_submitted)
                    submitted.emplace_back(event.subject.ticket.owner.turn_id, event.subject.op);
                else if constexpr (Event::mark == n::Mark::released)
                    releases.fetch_add(1, std::memory_order_release);
            },
            value.observation);
    }
};

constexpr char observation_id[] = "package:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa:completed";
struct TestSink final : b::DialogueTextSink {
    bool taken{};
    std::optional<b::ObservationOpening>
    take_observation(n::BackgroundInput input) noexcept override {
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
    void interject(std::string_view, std::string_view message,
                   b::InterjectionAccess) noexcept override {
        check(message != observation_id);
    }
    ScenarioResult& result;
    explicit TestSink(ScenarioResult& r) : result(r) {}
    b::OpeningContext take_opening_context(std::string_view, std::string_view) noexcept override {
        return {n::channel::UserRoute{"fixture", "local", "{}", "scope-a", {}}, {}, {}};
    }
    n::Reply::Result enqueue(b::DialogueTextDelivery delivery) noexcept override {
        auto id = "local-" + delivery.message;
        result.outbox.push_back(std::move(delivery));
        return n::OutboxAccepted{std::move(id)};
    }
    bool finish_tool_message(b::DialogueTextDelivery delivery) noexcept override {
        result.tool_messages.push_back(std::move(delivery));
        return true;
    }
    void preview(b::DialogueTextDelivery delivery) noexcept override {
        result.previews.push_back(std::move(delivery));
    }
    void diagnose(b::DialogueTextDiagnostic value) noexcept override {
        result.diagnostics.push_back(std::move(value));
    }
    void settled(b::DialogueTextSettlement value) noexcept override {
        result.settlements.push_back(std::move(value));
    }
};

ScenarioResult
run_scenario(std::string const& lib_dir, std::string const& root, std::string const& server_url,
             bool tools_enabled,
             std::function<b::ToolCallOutcome(b::ToolCallRequest const&)> tool_fn,
             std::function<void(n::Resident&, n::Trace const&, FixtureToolPort*)> hook = {},
             std::uint64_t tool_delay_ms = 2, bool hold_tools = false, bool observation = false) {
    ScenarioResult out;
    TestTrace trace;
    b::DialogueTextEffects effects;
    auto subscription = effects.subscribe_core_events([&out](std::string wire) {
        auto frame = ir::Json::parse(wire, nullptr, false);
        check(frame.is_object() && frame.contains("event"));
        check(!frame["event"].contains("arguments") && !frame["event"].contains("content"));
        out.topics.push_back(frame["topic"].get<std::string>());
        if (out.topics.back() == "turn.end")
            check(frame.at("state").at("turns").empty());
        return true;
    });
    check(subscription != 0);
    FixtureToolPort* raw_port = nullptr;

    struct Service final : n::LoopService {
        b::DialogueTextEffects& port;
        ScenarioResult& out;
        std::string root, lib_dir, url;
        bool tools_enabled;
        std::function<b::ToolCallOutcome(b::ToolCallRequest const&)> tool_fn;
        std::uint64_t delay_ms;
        bool hold_tools;
        FixtureToolPort*& raw_port;
        b::DialogueClose closure;

        Service(b::DialogueTextEffects& p, ScenarioResult& o, std::string r, std::string l,
                std::string u, bool t,
                std::function<b::ToolCallOutcome(b::ToolCallRequest const&)> fn, std::uint64_t d,
                bool hold, FixtureToolPort*& rp)
            : port(p), out(o), root(std::move(r)), lib_dir(std::move(l)), url(std::move(u)),
              tools_enabled(t), tool_fn(std::move(fn)), delay_ms(d), hold_tools(hold),
              raw_port(rp) {}

        bool attach(uv_loop_s* loop) noexcept override {
            auto key = p::runtime_key::resolve(root, p::runtime_key::Policy::create_if_pristine);
            check(key.failure.ok() && key.key);
            auto owner =
                std::make_unique<b::DialogueOwner>(root, std::move(*key.key), descriptors(), 4);
            auto step = owner->start();
            while (auto* wait = std::get_if<b::DialogueWait>(&step)) {
                check(wait_fd(wait->fd) == 0);
                step = owner->advance(wait->ticket);
            }
            check(std::holds_alternative<b::DialogueStarted>(step));
            auto generation = configure_owner(*owner, make_mount(lib_dir, url));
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
            surface_policy.tool_choice = tools_enabled ? "auto" : "none";
            b::DialogueTextRecipe recipe{std::move(policy),
                                         {std::move(surface_policy), "", "pal:resident", "", ""},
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
            check(port.attach(loop, std::move(owner), std::move(recipe),
                              std::make_unique<TestSink>(out)));
            if (tools_enabled) {
                auto tp = std::make_unique<FixtureToolPort>(loop, make_echo_tools(), tool_fn,
                                                            delay_ms, hold_tools);
                raw_port = tp.get();
                check(port.bind_tool_port(std::move(tp)));
            }
            return true;
        }
        void shutdown() noexcept override {
            if (raw_port) {
                out.tool_calls = raw_port->seen_calls;
                out.tool_began = raw_port->began;
                out.tool_sealed = raw_port->sealed;
                out.tool_interrupted = raw_port->interrupted;
                out.tool_ended = raw_port->ended;
                raw_port = nullptr;
            }
            closure = port.detach();
        }
    } service(effects, out, root, lib_dir, server_url, tools_enabled, std::move(tool_fn),
              tool_delay_ms, hold_tools, raw_port);

    auto resident = take<std::unique_ptr<n::Resident>>(n::Resident::create(
        {16, 32, 2}, {effects.bind_effects(), trace.bind_observer(), {}, service.bind_service()}));
    check(bool(resident));
    if (hook) {
        trace.on_trace = [&](n::Trace const& ev) { hook(*resident, ev, raw_port); };
    }
    auto await_release = [&](unsigned count) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (trace.releases.load(std::memory_order_acquire) < count &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        check(trace.releases.load(std::memory_order_acquire) >= count);
    };
    if (observation) {
        for (unsigned i = 0; i < 4; ++i) {
            auto receive = ::pal::native_v1::ReceiptSink<n::BackgroundReceipt>{
                [expected = i == 2](n::BackgroundReceipt receipt) noexcept {
                    if (auto* started = std::get_if<n::BackgroundAdmitted>(&receipt)) {
                        check(started->owner.turn_id == observation_id &&
                              started->owner.kind == n::TurnKind::background);
                        return;
                    }
                    auto* ended = std::get_if<n::BackgroundEnded>(&receipt);
                    check(ended && ended->owner.turn_id == observation_id &&
                          ended->close.has_value() == expected);
                    if (expected)
                        check(ended->exit == n::ExitKind::completed &&
                              ended->close->memory == n::MemoryStatus::closed &&
                              ended->close->checkpoint == n::ClosePoint::saved);
                    else
                        check(ended->exit == n::ExitKind::aborted);
                }};
            check(resident->post(n::BackgroundOffer{{observation_id, i < 2 ? 40u + i : 42u},
                                                    std::move(receive)}) == n::Enqueue::queued);
            await_release(i + 1);
        }
    } else {
        check(resident->post(n::UserInput{"turn-1", std::string{"run tools please"},
                                          "binding-1"}) == n::Enqueue::queued);
        await_release(1);
    }
    auto drain = resident->stop_and_join();
    check(drain.clean && drain.unresolved.empty() && !drain.terminal_close);
    check(service.closure.closed);
    effects.unsubscribe_core_events(subscription);
    check(out.topics.front() == "runtime.snapshot");
    check(std::count(out.topics.begin(), out.topics.end(), "turn.start") ==
          std::count(out.topics.begin(), out.topics.end(), "turn.end"));
    out.submitted = std::move(trace.submitted);
    return out;
}

std::string make_temp_dir(std::string const& suffix) {
    auto dir = std::filesystem::temp_directory_path() /
               ("pal-native-tool-loop-" + suffix + "-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    check(!ec);
    return dir.string();
}

void cleanup_dir(std::string const& dir) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

b::ToolCallOutcome make_echo_result(b::ToolCallRequest const& req, bool commit_ok = true,
                                    bool* committed_flag = nullptr, bool* aborted_flag = nullptr,
                                    bool* acked_flag = nullptr) {
    std::string v = req.arguments.contains("v") && req.arguments["v"].is_string()
                        ? req.arguments["v"].get<std::string>()
                        : "";
    b::ToolCallResult out;
    out.result.value.call_id = req.call_id;
    out.result.value.name = req.tool_name;
    out.result.value.content = "echo:" + v;
    out.result.value.ok = true;
    out.result.value.status = "ok";
    out.result.structured_json = "{\"echo\":\"" + v + "\"}";
    out.provider_id = "fixture.echo";
    if (committed_flag || !commit_ok) {
        out.commit_delivery = [commit_ok, committed_flag]() {
            if (committed_flag)
                *committed_flag = true;
            return commit_ok;
        };
    }
    if (aborted_flag) {
        out.abort_delivery = [aborted_flag]() {
            *aborted_flag = true;
            return true;
        };
    }
    if (acked_flag) {
        out.acknowledge = [acked_flag]() {
            *acked_flag = true;
            return true;
        };
    }
    return out;
}

void test_multi_round_and_restore(std::string const& lib_dir) {
    auto dir = make_temp_dir("multi-round");
    int round = 0;
    LoopbackModelServer server([&](std::string const& body) {
        ++round;
        auto parsed = ir::parse_json(body);
        check(std::holds_alternative<ir::Json>(parsed));
        auto const& doc = std::get<ir::Json>(parsed);
        check(doc.contains("tools") && doc["tools"].is_array() && doc["tools"].size() == 1);
        check(doc["tools"][0]["function"]["name"] == "echo_tool");
        if (round == 1) {
            return completion_tools_json(
                "cmpl-1", "Checking two values...",
                {{"call_1", R"({"v":"alpha"})"}, {"call_2", R"({"v":"beta"})"}});
        }
        // Round 2 must include assistant tool_calls and both tool result messages!
        bool saw_alpha = false, saw_beta = false;
        for (auto const& msg : doc["messages"]) {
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
        check(saw_alpha && saw_beta);
        return completion_text_json("cmpl-2", "Combined alpha and beta.");
    });

    bool acked = false;
    auto res = run_scenario(lib_dir, dir, server.url(), true, [&](b::ToolCallRequest const& req) {
        return make_echo_result(req, true, nullptr, nullptr, &acked);
    });
    check(res.topics == std::vector<std::string>{"runtime.snapshot", "turn.start",
                                                 "turn.tool_call_before", "turn.tool_call_after",
                                                 "turn.tool_result_committed",
                                                 "turn.tool_call_before", "turn.tool_call_after",
                                                 "turn.tool_result_committed", "turn.end"});
    if (round != 2) {
        std::cerr << "round=" << round << " tool_calls=" << res.tool_calls.size()
                  << " diags=" << res.diagnostics.size() << " submitted=" << res.submitted.size()
                  << "\n";
        for (auto const& d : res.diagnostics)
            std::cerr << "  diag domain=" << int(d.domain) << " kind=" << int(d.kind)
                      << " msg=" << d.diagnostic << "\n";
        for (auto const& [t, op] : res.submitted)
            std::cerr << "  op=" << int(op) << "\n";
    }
    check(round == 2);
    check(res.tool_calls.size() == 2);
    check(res.tool_calls[0].call_id == "call_1" && res.tool_calls[0].position.index == 0 &&
          res.tool_calls[0].position.count == 2);
    check(res.tool_calls[1].call_id == "call_2" && res.tool_calls[1].position.index == 1 &&
          res.tool_calls[1].position.count == 2);
    check(acked);
    check(res.previews.empty() && res.tool_messages.size() == 1 &&
          res.tool_messages[0].text == "Checking two values...");
    check(res.outbox.size() == 1 && res.outbox[0].text == "Combined alpha and beta.");
    check(res.tool_began.size() == 1 && res.tool_sealed.size() == 1 && res.tool_ended.size() == 1);
    // Cold restore must cleanly restore the persisted multi-round tool turn!
    auto restored = b::read_cold_restore(dir, descriptors());
    check(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
          restored.memory->records->index().keys.size() == 1);
    cleanup_dir(dir);
}

void test_background(std::string const& lib_dir) {
    auto dir = make_temp_dir("background");
    int round = 0;
    LoopbackModelServer server([&](std::string const& body) {
        ++round;
        check(body.find("Background package result for demo") != body.npos);
        for (auto private_value :
             {"original-binding", "private-destination", "initiating-scope", "run tools please"})
            check(body.find(private_value) == body.npos);
        if (round == 1)
            return completion_tools_json("observation-1", "", {{"call_bg", R"({"v":"verify"})"}});
        check(body.find("echo:verify") != body.npos);
        return completion_text_json("observation-2", "Package verified.");
    });
    auto res = run_scenario(
        lib_dir, dir, server.url(), true,
        [](b::ToolCallRequest const& request) { return make_echo_result(request); }, {}, 1, false,
        true);
    check(round == 2 && res.tool_calls.size() == 1 && res.tool_began.size() == 1 &&
          res.tool_ended.size() == 1);
    check(res.outbox.size() == 1 && res.outbox[0].binding == "original-binding" &&
          res.outbox[0].message == observation_id && res.outbox[0].text == "Package verified.");
    check(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::completed);
    auto restored = b::read_cold_restore(dir, descriptors());
    check(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
          restored.memory->records->index().keys.size() == 1);
    auto key = restored.memory->records->lookup(observation_id);
    auto series =
        take<h::MessageSeries>(restored.memory->records->read_messages(observation_id, key.token));
    check(series && !series->empty());
    auto const& opening = series->front();
    check(opening->message_id == observation_id &&
          opening->semantic_kind == "runtime_context_artifact" && opening->role == ir::Role::user);
    check(std::holds_alternative<std::monostate>(opening->owner.conversation.origin));
    check(std::get<ir::Text>(opening->parts.at(0)).text == "Background package result for demo");
    cleanup_dir(dir);
}
void test_side_sealed_round(std::string const& lib_dir) {
    auto dir = make_temp_dir("side-round");
    // Assert on actual provider wire, not only the semantic projection.
    ir::Json first_main_prefix;
    LoopbackModelServer server([&](std::string const& body) {
        auto const has = [&](std::string_view value) { return body.find(value) != body.npos; };
        if (has("side-before-seal")) {
            check(!has("main-only-input") && !has("sealed-one"));
            return completion_text_json("side-before", "before");
        }
        if (has("side-pinned-one") || has("side-fresh-two") || has("side-after-close") ||
            has("side-final-seal")) {
            check(has("main-only-input") && has("sealed-one") && !has("side-before-seal"));
            const bool past_first = !has("side-pinned-one");
            const bool terminal = has("side-after-close") || has("side-final-seal");
            check(has("sealed-two") == past_first && has("main-followup-in-R") == past_first &&
                  has("main-terminal-answer") == terminal);
            auto wire = ir::Json::parse(body);
            if (!past_first) {
                auto side_prefix = wire.at("messages");
                side_prefix.erase(side_prefix.size() - 1);
                check(side_prefix.dump() == first_main_prefix.dump());
            }
            int input = 0, one = 0, two = 0, final = 0;
            for (auto const& msg : wire.at("messages")) {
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
            check(input == 1 && one == 1 && two == int(past_first) && final == int(terminal));
            return completion_text_json("side-answer", "snapshot OK");
        }
        check(has("main-only-input") && !has("side-pinned-one") && !has("side-fresh-two"));
        if (has("sealed-two"))
            return completion_text_json("main-final", "main-terminal-answer");
        if (has("sealed-one")) {
            check(has("main-followup-in-R"));
            first_main_prefix = ir::Json::parse(body).at("messages");
            first_main_prefix.erase(first_main_prefix.size() - 1);
            return completion_tools_json("main-two", "", {{"call_two", R"({"v":"second"})"}});
        }
        return completion_tools_json("main-one", "", {{"call_one", R"({"v":"first"})"}});
    });

    const auto db_path = dir + "/settings.sqlite";
    sqlite3* db = nullptr;
    check(sqlite3_open(db_path.c_str(), &db) == SQLITE_OK);
    check(
        sqlite3_exec(
            db,
            "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,"
            "setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);"
            "INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','endpoint','initial');"
            "INSERT INTO pal_runtime_settings VALUES('think_level:endpoint','off','initial');",
            nullptr, nullptr, nullptr) == SQLITE_OK);
    check(sqlite3_close(db) == SQLITE_OK);
    auto key = p::runtime_key::resolve(dir, p::runtime_key::Policy::create_if_pristine);
    check(key.failure.ok() && key.key);
    b::DialogueOwner owner(dir, std::move(*key.key), descriptors(), 4);
    auto await = [&](b::DialogueStep step) {
        while (auto* wait = std::get_if<b::DialogueWait>(&step)) {
            check(wait_fd(wait->fd) == 0);
            step = owner.advance(wait->ticket);
        }
        if (auto* fault = std::get_if<b::DialogueFault>(&step))
            std::cerr << "side round fixture dialogue fault " << static_cast<int>(fault->code)
                      << '\n';
        return step;
    };
    take<b::DialogueStarted>(await(owner.start()));
    auto generation = configure_owner(owner, make_mount(lib_dir, server.url()));
    auto setting =
        take<b::DialogueControlReceipt>(await(owner.control(m::settings::Configure{db_path})));
    check(bool(take<m::settings::Reply>(std::move(setting.value))));
    std::string stamp = "2026-12-17T00:00:00+00:00";
    auto observed = take<b::DialogueControlReceipt>(
        await(owner.control(m::HostCatalogueSettingsQuery{generation, false, stamp})));
    check(take<m::HostCatalogueSettingsReceipt>(std::move(observed.value)).code ==
          m::HostCatalogCode::ok);

    auto spec = [&](std::string id, std::string text, bool side) {
        auto epoch = take<pr::EpochObservation>(side ? owner.side_epoch() : owner.epoch());
        auto body = epoch.cold() ? std::optional<std::string>{"native tool prompt"} : std::nullopt;
        std::vector<pr::EpochContribution> contrib{
            {{"identity", "system", "", "", 0, 0, true, false, false},
             {"private.identity", "", false, false},
             std::move(body),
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
        surface.tool_choice = side ? "none" : "auto";
        b::DialogueInput result{id,
                                id + "-user",
                                std::move(text),
                                stamp,
                                id + "-assistant",
                                "private-continuity",
                                std::move(epoch),
                                std::move(contrib),
                                pr::RuntimePlacement::history,
                                std::move(policy),
                                {std::move(surface), "", "pal:resident", "", ""},
                                {0, 0, 0, 16, 0, 0, false, false, false, true},
                                5000,
                                false};
        result.transient = side;
        result.tools_enabled = !side;
        if (!side)
            result.frozen_tools = make_echo_tools();
        return result;
    };
    auto side = [&](std::string tag) { return owner.begin(spec(tag, tag, true)); };
    auto check_side = [&](b::DialogueStep step, std::string_view text) {
        auto result = take<b::DialogueTurn>(await(std::move(step)));
        check(result.transient && result.joined && result.response && !result.failure &&
              !result.memory_closed && !result.checkpoint);
        check(std::get<ir::Text>(result.response->message.parts.front()).text == text);
    };
    auto response = [&](b::DialogueTicket ticket) {
        auto prepared = take<b::DialoguePrepared>(await(owner.preflight(ticket)));
        return take<b::DialogueDraft>(await(owner.submit(prepared.ticket)));
    };
    auto tool_result = [&](b::DialogueDraft draft, std::string call, std::string value) {
        auto batch = take<b::DialogueAcceptedBatch>(owner.accept(draft.ticket));
        ir::AuthoredToolResult result;
        result.value.call_id = call;
        result.value.name = "echo_tool";
        result.value.content = std::move(value);
        result.value.ok = true;
        result.value.status = "ok";
        auto point = take<b::DialogueToolRecorded>(
            owner.record_tool_result(batch.ticket, std::move(call), std::move(result), stamp));
        check(point.remaining == 0);
        return point.ticket;
    };
    bool last_queued = false;
    auto seal = [&](b::DialogueTicket ticket) {
        auto sealed = take<b::DialogueCloseReady>(await(owner.seal_round(ticket)));
        check(sealed.round_point &&
              (std::holds_alternative<b::DialogueCheckpoint>(*sealed.round_point) ||
               std::holds_alternative<b::DialogueRoundQueued>(*sealed.round_point)));
        last_queued = std::holds_alternative<b::DialogueRoundQueued>(*sealed.round_point);
        return sealed.ticket;
    };
    auto opened = take<b::DialogueOpened>(owner.begin(spec("main", "main-only-input", false)));
    auto admitted = take<b::DialogueOpened>(await(owner.checkpoint_opening(opened.ticket)));
    auto first_result = tool_result(response(admitted.ticket), "call_one", "sealed-one");
    check_side(side("side-before-seal"), "before");
    auto first = seal(first_result);
    check(last_queued);
    check(take<b::DialogueClarified>(
              owner.clarify(first, {{"main-followup", "main-followup-in-R", stamp}}, stamp))
              .changed);
    auto pinned = side("side-pinned-one");
    check(std::holds_alternative<b::DialogueWait>(pinned));
    auto second = seal(tool_result(response(first), "call_two", "sealed-two"));
    check_side(std::move(pinned), "snapshot OK");
    check_side(side("side-fresh-two"), "snapshot OK");
    auto accepted = take<b::DialogueCloseReady>(owner.accept(response(second).ticket));
    auto final = seal(accepted.ticket);
    check(!last_queued);
    check_side(side("side-final-seal"), "snapshot OK");
    auto closed = take<b::DialogueTurn>(await(owner.close_turn(final)));
    check(closed.memory_closed && closed.checkpoint && !closed.failure);
    check_side(side("side-after-close"), "snapshot OK");
    check(owner.close().closed);
    cleanup_dir(dir);
}

void test_interject_between_rounds(std::string const& lib_dir) {
    auto dir = make_temp_dir("interject");
    int round = 0;
    bool saw_interjection = false;
    LoopbackModelServer server([&](std::string const& body) {
        ++round;
        if (round == 1)
            return completion_tools_json("cmpl-i1", "", {{"call_i1", R"({"v":"step1"})"}});
        if (body.find("extra user clarification") != std::string::npos)
            saw_interjection = true;
        return completion_text_json("cmpl-i2", "Got your clarification.");
    });

    std::atomic<bool> injected{false};
    auto res = run_scenario(
        lib_dir, dir, server.url(), true,
        [&](b::ToolCallRequest const& req) { return make_echo_result(req); },
        [&](n::Resident& resident, n::Trace const& ev, FixtureToolPort* port) {
            if (std::holds_alternative<n::TraceEvent<n::Mark::batch_accepted, n::TraceEffect>>(
                    ev.observation) &&
                !injected.exchange(true)) {
                (void)resident.post(n::UserInput{
                    "interject-1", std::string{"extra user clarification"}, "binding-1"});
            }
            if (auto* queued =
                    std::get_if<n::TraceEvent<n::Mark::queued_user, std::monostate, std::string>>(
                        &ev.observation)) {
                if (queued->status == "interject-1" && port)
                    port->release_held();
            }
        },
        1, /*hold_tools=*/true);
    if (round != 2 || !saw_interjection) {
        std::cerr << "interject debug: round=" << round << " saw=" << saw_interjection
                  << " diags=" << res.diagnostics.size() << "\n";
        for (auto const& d : res.diagnostics)
            std::cerr << "  diag: " << d.diagnostic << "\n";
    }
    check(round == 2);
    check(saw_interjection);
    check(res.diagnostics.empty());
    check(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::completed);
    check(res.outbox.size() == 1 && res.outbox[0].text == "Got your clarification.");
    cleanup_dir(dir);
}

void test_stagnation_triggers_finalization_and_fallback(std::string const& lib_dir) {
    auto dir = make_temp_dir("stagnation");
    int round = 0;
    bool saw_finalization_directive = false;
    bool kept_tools_in_finalization = false;
    LoopbackModelServer server([&](std::string const& body) {
        ++round;
        if (round <= 3) {
            return completion_tools_json("cmpl-s" + std::to_string(round), "",
                                         {{"call_s" + std::to_string(round), R"({"v":"same"})"}});
        }
        // Round 4 is finalization mode: wire must KEEP tools (prompt cache stability)
        // AND carry the finalization directive!
        auto parsed = ir::parse_json(body);
        check(std::holds_alternative<ir::Json>(parsed));
        auto const& doc = std::get<ir::Json>(parsed);
        kept_tools_in_finalization =
            doc.contains("tools") && doc["tools"].is_array() && doc["tools"].size() == 1;
        saw_finalization_directive =
            body.find("Tool execution has been terminated.") != std::string::npos;
        // Obstinately emit another tool call during finalization -> must NOT execute, must emit fallback!
        return completion_tools_json("cmpl-s4", "", {{"call_s4", R"({"v":"same"})"}});
    });

    auto res = run_scenario(lib_dir, dir, server.url(), true,
                            [&](b::ToolCallRequest const& req) { return make_echo_result(req); });
    check(round == 4);
    check(res.tool_calls.size() == 3); // 4th call MUST NOT execute!
    check(kept_tools_in_finalization);
    check(saw_finalization_directive);
    check(res.outbox.size() == 1);
    check(res.outbox[0].text.find("I stopped the tool loop to avoid getting stuck.") !=
          std::string::npos);
    cleanup_dir(dir);
}

void test_invalid_result_encoding(std::string const& lib_dir) {
    auto dir = make_temp_dir("invalid-result");
    LoopbackModelServer server([&](std::string const&) {
        return completion_tools_json("cmpl-wire", "", {{"call_wire", R"({"v":"bad"})"}});
    });
    bool committed = false, aborted = false, acked = false;
    auto res = run_scenario(lib_dir, dir, server.url(), true, [&](b::ToolCallRequest const& req) {
        auto value = make_echo_result(req, true, &committed, &aborted, &acked);
        auto& result = std::get<b::ToolCallResult>(value);
        result.result.structured_json.reset();
        result.result.value.structured = ir::Json{{"bad", std::string(1, static_cast<char>(0xff))}};
        return value;
    });
    check(!committed && aborted && !acked);
    check(res.outbox.empty() && res.tool_calls.size() == 1);
    check(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::aborted);
    cleanup_dir(dir);
}
void test_post_commit_failure(std::string const& lib_dir) {
    for (bool invalid_context : {true, false}) {
        auto dir = make_temp_dir("post-commit");
        LoopbackModelServer server([&](std::string const&) {
            return completion_tools_json("cmpl-post", "", {{"call_post", R"({"v":"published"})"}});
        });
        bool committed = false, aborted = false;
        unsigned acked = 0, whole = 0;
        auto res =
            run_scenario(lib_dir, dir, server.url(), true, [&](b::ToolCallRequest const& req) {
                auto value = make_echo_result(req, true, &committed, &aborted);
                auto& result = std::get<b::ToolCallResult>(value);
                if (invalid_context)
                    result.result.value.content = *result.result.structured_json;
                else
                    result.result.value.content = "preview";
                result.full_publication = [&](std::string scope) {
                    check(scope == "scope-a");
                    ++whole;
                };
                result.acknowledge = [&]() {
                    ++acked;
                    return invalid_context;
                };
                if (invalid_context)
                    result.contexts.push_back({"body", "context", "[]", {}});
                return value;
            });
        check(committed && !aborted && acked == 1 && whole == unsigned(invalid_context));
        check(std::count(res.topics.begin(), res.topics.end(), "turn.tool_result_committed") == 1);
        check(res.outbox.empty() && res.tool_calls.size() == 1);
        check(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::aborted);
        cleanup_dir(dir);
    }
}
void test_delivery_commit_rollback(std::string const& lib_dir) {
    auto dir = make_temp_dir("rollback");
    LoopbackModelServer server([&](std::string const&) {
        return completion_tools_json("cmpl-r1", "", {{"call_rb", R"({"v":"failcommit"})"}});
    });

    bool committed_called = false, aborted_called = false, acked_called = false;
    auto res = run_scenario(lib_dir, dir, server.url(), true, [&](b::ToolCallRequest const& req) {
        auto value =
            make_echo_result(req, false, &committed_called, &aborted_called, &acked_called);
        auto& result = std::get<b::ToolCallResult>(value);
        result.result.value.content = *result.result.structured_json;
        result.full_publication = [](std::string) { check(false); };
        return value;
    });
    check(committed_called && aborted_called && !acked_called);
    check(std::count(res.topics.begin(), res.topics.end(), "turn.tool_result_committed") == 0);
    check(res.outbox.empty());
    check(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::aborted);
    // L1 must have rolled back the tool result cleanly before closing!
    auto restored = b::read_cold_restore(dir, descriptors());
    check(restored.code == b::ColdRestoreCode::prepared && restored.memory);
    cleanup_dir(dir);
}

void test_interrupt_drains_accepted_batch(std::string const& lib_dir) {
    auto dir = make_temp_dir("interrupt");
    int round = 0;
    LoopbackModelServer server([&](std::string const&) {
        ++round;
        return completion_tools_json(
            "cmpl-int1", "", {{"call_int1", R"({"v":"one"})"}, {"call_int2", R"({"v":"two"})"}});
    });

    std::atomic<bool> interrupted{false};
    auto res = run_scenario(
        lib_dir, dir, server.url(), true,
        [&](b::ToolCallRequest const& req) { return make_echo_result(req); },
        [&](n::Resident& resident, n::Trace const& ev, FixtureToolPort* port) {
            if (auto* accepted =
                    std::get_if<n::TraceEvent<n::Mark::batch_accepted, n::TraceEffect>>(
                        &ev.observation)) {
                if (!interrupted.exchange(true)) {
                    (void)resident.post(n::Interrupt{accepted->subject.ticket.owner});
                }
            }
            if (std::holds_alternative<n::TraceEvent<n::Mark::stop_latched, n::Lease>>(
                    ev.observation) &&
                port) {
                port->release_held();
            }
        },
        1, /*hold_tools=*/true);
    check(round == 1);                 // No Round 2 generation after stop_latched!
    check(res.tool_calls.size() == 2); // Accepted batch MUST finish ALL calls!
    check(res.tool_interrupted.size() == 1);
    check(res.tool_sealed.size() == 1);
    check(res.outbox.empty());
    check(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::interrupted);
    cleanup_dir(dir);
}

void test_text_only_still_refuses_tool_calls(std::string const& lib_dir) {
    auto dir = make_temp_dir("text-only-refuse");
    LoopbackModelServer server([&](std::string const&) {
        return completion_tools_json("cmpl-t1", "", {{"call_t1", R"({"v":"nope"})"}});
    });

    auto res = run_scenario(lib_dir, dir, server.url(), /*tools_enabled=*/false,
                            [&](b::ToolCallRequest const& req) { return make_echo_result(req); });
    check(res.tool_calls.empty());
    check(res.outbox.empty());
    check(!res.diagnostics.empty());
    check(res.settlements.size() == 1 && res.settlements[0].kind == n::ExitKind::aborted);
    cleanup_dir(dir);
}
void test_observation_projection() {
    b::DialogueTextEffects source;
    std::vector<ir::Json> frames;
    auto sink = source.subscribe_core_events([out = &frames](std::string wire) {
        auto frame = ir::Json::parse(wire, nullptr, false);
        check(frame.is_object());
        out->push_back(std::move(frame));
        return true;
    });
    check(sink != 0 && frames.size() == 1 && frames.back().at("topic") == "runtime.snapshot");
    source.fire_core_event("turn.start", {{"turn_id", "a"}});
    check(frames.back().at("state").at("turns").size() == 1);
    source.fire_core_event("turn.start", {{"turn_id", "a"}});
    check(frames.size() == 3 && !frames.back().contains("state"));
    source.fire_core_event("turn.start", {{"turn_id", "b"}});
    source.fire_core_event("turn.start", {{"turn_id", "a"}});
    check(frames.back().at("state").at("turns") ==
          ir::Json::array({{{"turn_id", "b"}}, {{"turn_id", "a"}}}));
    source.fire_core_event("turn.tool_call_before",
                           {{"turn_id", "a"}, {"call_id", "new"}, {"round", 4}, {"tool_count", 3}});
    source.fire_core_event("turn.tool_call_after", {{"turn_id", "a"}, {"call_id", "old"}});
    check(frames.back().at("state").at("turns").at(1).at("tool").at("call_id") == "new");
    source.fire_core_event("turn.tool_call_after", {{"turn_id", "a"}, {"call_id", "new"}});
    auto current = frames.back().at("state").at("turns").at(1);
    check(!current.contains("tool") && current.at("round") == 4 && current.at("tool_count") == 3);
    source.fire_core_event("turn.end", {{"turn_id", "a"}});
    check(frames.back().at("state").at("turns").size() == 1);
    source.fire_core_event("turn.end", {{"turn_id", "a"}});
    check(!frames.back().contains("state"));
    source.fire_core_event("failure.started", {{"failure_id", "f"}});
    source.fire_core_event("failure.safe_mode_started", {{"failure_id", "f"}});
    source.fire_core_event("failure.finished", {{"failure_id", "f"}});
    check(frames.back().at("state").at("failures").empty() &&
          frames.back().at("state").at("safe_modes").size() == 1);
    source.unsubscribe_core_events(sink);
    source.fire_core_event("failure.safe_mode_finished", {{"failure_id", "f"}});
    auto count = frames.size();
    auto renewed = source.subscribe_core_events([out = &frames](std::string wire) {
        out->push_back(ir::Json::parse(wire, nullptr, false));
        return true;
    });
    check(renewed != 0 && frames.size() == count + 1 &&
          frames.back().at("event").at("safe_modes").empty());
    check(frames.back().at("event").at("turns").size() == 1 &&
          frames.back().at("event").at("turns").at(0).at("turn_id") == "b");
    source.unsubscribe_core_events(renewed);
}
} // namespace

int main(int argc, char** argv) {
    test_observation_projection();
    check(argc >= 2);
    std::string lib_dir = argv[1];
    {
        b::DialogueTextEffects source;
        std::vector<std::string> topics;
        auto sink = source.subscribe_core_events([&topics](std::string wire) {
            auto frame = ir::Json::parse(wire, nullptr, false);
            topics.push_back(frame.at("topic").get<std::string>());
            return true;
        });
        source.fire_core_event("fixture.pulse", {{"n", 1}});
        source.unsubscribe_core_events(sink);
        source.fire_core_event("fixture.pulse", {{"n", 2}});
        check(topics == std::vector<std::string>{"runtime.snapshot", "fixture.pulse"});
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
