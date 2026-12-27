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
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <source_location>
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
namespace ir = pal::native_v1::ir;
namespace ex = pal::native_v1::execution;
namespace h = pal::native_v1::history;

namespace {
void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << "native tool execution driver failed at line " << where.line() << '\n';
        std::abort();
    }
}
template <class T, class V>
T take(V value, std::source_location where = std::source_location::current()) {
    check(std::holds_alternative<T>(value), where);
    return std::get<T>(std::move(value));
}
b::ColdRestoreInput descriptors(std::string shape = "openai_completion") {
    return {{"pal:resident",
             {{"memory", "6", {"6"}, 100}, {"execution", "2", {"2"}, 200}},
             p::manifest::Mode::compile,
             {},
             {}},
            {std::move(shape)},
            ""};
}
const std::string kDigest(64, 'c');

class LoopbackModelServer {
    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    std::function<std::string(std::string const&)> handler_;

  public:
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
            if (::poll(&pfd, 1, 50) <= 0)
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
        std::size_t header_end = std::string::npos, content_len = 0;
        bool chunked = false, sent_continue = false;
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
                    else if (auto pos = headers.find("content-length:"); pos != std::string::npos)
                        content_len = static_cast<std::size_t>(
                            std::strtoull(headers.c_str() + pos + 15, nullptr, 10));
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
                auto chunk_size = static_cast<std::size_t>(
                    std::strtoull(raw.substr(pos, crlf - pos).c_str(), nullptr, 16));
                pos = crlf + 2;
                if (chunk_size == 0 || pos + chunk_size > raw.size())
                    break;
                body.append(raw, pos, chunk_size);
                pos += chunk_size + 2;
            }
        } else {
            body = raw.substr(header_end + 4, content_len);
        }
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

struct CallSpec {
    std::string id, name, args_json;
};

std::string completion_calls(std::string const& id, std::vector<CallSpec> const& calls) {
    ir::Json tool_calls = ir::Json::array();
    for (auto const& c : calls) {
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
                                        {"tool_calls", std::move(tool_calls)}}},
                                      {"finish_reason", "tool_calls"}}})},
        {"usage", {{"prompt_tokens", 16}, {"completion_tokens", 8}, {"total_tokens", 24}}}};
    return doc.dump();
}

std::string completion_text(std::string const& id, std::string const& text) {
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

m::MountInput make_mount(std::string const& dir, std::string url,
                         std::string const& shape = "openai_completion") {
    auto root = std::filesystem::path(dir);
    return {(root / ("pal_model_" + shape + ".so")).string(),
            "endpoint",
            "offline",
            std::move(url),
            shape,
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
        {config.shape, "endpoint", "offline"},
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

std::string make_temp_dir(std::string const& suffix) {
    auto dir = std::filesystem::temp_directory_path() /
               ("pal-native-tool-exec-" + suffix + "-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    check(!ec);
    return dir.string();
}

struct RunOut {
    std::vector<b::DialogueTextDelivery> outbox;
    std::vector<b::DialogueTextSettlement> settlements;
    std::vector<b::DialogueTextDiagnostic> diagnostics;
};

struct Trace final : n::Observer {
    std::atomic<unsigned> releases{0};
    void observe(n::Trace value) noexcept override {
        if (std::holds_alternative<n::TraceEvent<n::Mark::released, n::Lease>>(value.observation))
            releases.fetch_add(1, std::memory_order_release);
    }
};

struct Sink final : b::DialogueTextSink {
    RunOut& out;
    explicit Sink(RunOut& o) : out(o) {}
    n::Reply::Result enqueue(b::DialogueTextDelivery delivery) noexcept override {
        auto id = "local-" + delivery.message;
        out.outbox.push_back(std::move(delivery));
        return n::OutboxAccepted{std::move(id)};
    }
    void preview(b::DialogueTextDelivery) noexcept override {}
    void diagnose(b::DialogueTextDiagnostic d) noexcept override {
        out.diagnostics.push_back(std::move(d));
    }
    void settled(b::DialogueTextSettlement s) noexcept override {
        out.settlements.push_back(std::move(s));
    }
};

RunOut run_with_host(std::string const& lib_dir, std::string const& root,
                     std::string const& server_url,
                     std::function<b::NativeToolHostOptions(std::thread::id)> build_options,
                     std::string shape = "openai_completion") {
    RunOut out;
    Trace trace;
    b::DialogueTextEffects effects;
    struct Service final : n::LoopService {
        b::DialogueTextEffects& port;
        RunOut& out;
        std::string root, lib_dir, url, shape;
        std::function<b::NativeToolHostOptions(std::thread::id)> build_options;
        b::DialogueClose closure;

        Service(b::DialogueTextEffects& p, RunOut& o, std::string r, std::string l, std::string u,
                std::string s, std::function<b::NativeToolHostOptions(std::thread::id)> fn)
            : port(p), out(o), root(std::move(r)), lib_dir(std::move(l)), url(std::move(u)),
              shape(std::move(s)), build_options(std::move(fn)) {}

        bool attach(uv_loop_s* loop) noexcept override {
            auto key = p::runtime_key::resolve(root, p::runtime_key::Policy::create_if_pristine);
            check(key.failure.ok() && key.key);
            auto owner = std::make_unique<b::DialogueOwner>(root, std::move(*key.key),
                                                            descriptors(shape), 4);
            auto step = owner->start();
            while (auto* wait = std::get_if<b::DialogueWait>(&step)) {
                check(wait_fd(wait->fd) == 0);
                step = owner->advance(wait->ticket);
            }
            check(std::holds_alternative<b::DialogueStarted>(step));
            auto generation = configure_owner(*owner, make_mount(lib_dir, url, shape));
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
            surface_policy.tool_choice = "none";
            b::DialogueTextRecipe recipe{std::move(policy),
                                         {std::move(surface_policy), "", "pal:resident", "", ""},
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
            check(port.attach(loop, std::move(owner), std::move(recipe),
                              std::make_unique<Sink>(out)));
            auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
                b::NativeToolExecutionHost::create(loop,
                                                   build_options(std::this_thread::get_id())));
            check(host->has_tools());
            check(port.bind_tool_port(std::move(host)));
            return true;
        }
        void shutdown() noexcept override {
            closure = port.detach();
        }
    } service(effects, out, root, lib_dir, server_url, std::move(shape), std::move(build_options));

    auto resident = take<std::unique_ptr<n::Resident>>(n::Resident::create(
        {16, 32, 2}, {effects.bind_effects(), trace.bind_observer(), {}, service.bind_service()}));
    check(resident->post(n::UserInput{"turn-1", std::string{"use native tools"}, "binding-1"}) ==
          n::Enqueue::queued);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (trace.releases.load(std::memory_order_acquire) < 1 &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(trace.releases.load(std::memory_order_acquire) >= 1);
    auto drain = resident->stop_and_join();
    check(drain.clean && drain.unresolved.empty() && !drain.terminal_close &&
          service.closure.closed);
    return out;
}

void test_pure_native_discovery_and_execution(std::string const& lib_dir) {
    auto dir = make_temp_dir("pure-native");
    int round = 0;
    bool saw_search = false, saw_man = false, saw_calc = false, saw_ping = false;
    LoopbackModelServer server([&](std::string const& body) {
        ++round;
        if (round == 1) {
            // Frozen wire tools must include call_tool, man_tool, native_ping, search_tools (NOT secret_calc directly!)
            auto parsed = ir::parse_json(body);
            check(std::holds_alternative<ir::Json>(parsed));
            auto const& tools = std::get<ir::Json>(parsed)["tools"];
            check(tools.is_array() && tools.size() == 4);
            check(tools[0]["function"]["name"] == "call_tool");
            check(tools[1]["function"]["name"] == "man_tool");
            check(tools[2]["function"]["name"] == "native_ping");
            check(tools[3]["function"]["name"] == "search_tools");
            return completion_calls("cmpl-1", {{"c1", "search_tools", R"({"query":"calc"})"}});
        }
        if (round == 2) {
            saw_search = body.find("secret_calc") != std::string::npos;
            return completion_calls("cmpl-2", {{"c2", "man_tool", R"({"alias":"secret_calc"})"}});
        }
        if (round == 3) {
            saw_man = body.find("native:math.calc") != std::string::npos;
            return completion_calls(
                "cmpl-3",
                {{"c3", "call_tool", R"({"alias":"secret_calc","arguments":{"a":19,"b":23}})"},
                 {"c4", "native_ping", R"({"msg":"hello"})"},
                 {"malformed", "call_tool", R"({"alias":"secret_calc","arguments":[]})"}});
        }
        check(body.find("invalid_arguments") != std::string::npos);
        saw_calc = body.find("42") != std::string::npos;
        saw_ping = body.find("pong:hello") != std::string::npos;
        return completion_text("cmpl-4", "Answer is 42 and pong:hello.");
    });

    auto out = run_with_host(lib_dir, dir, server.url(), [](std::thread::id) {
        b::NativeToolHostOptions opts;
        ir::ToolDefinition ping_def{
            "native_ping",
            "Ping directly",
            {{"type", "object"}, {"properties", {{"msg", {{"type", "string"}}}}}}};
        opts.native_tools.push_back({b::ToolSchedule::serial,
                                     std::move(ping_def),
                                     "native:net.ping",
                                     "net",
                                     "Direct ping",
                                     {"net"},
                                     ex::Mode::direct,
                                     [](b::ToolCallRequest const& req) {
                                         b::ToolCallResult r;
                                         r.result.value.call_id = req.call_id;
                                         r.result.value.name = req.tool_name;
                                         r.result.value.content =
                                             "pong:" + req.arguments["msg"].get<std::string>();
                                         r.result.value.ok = true;
                                         r.result.value.status = "ok";
                                         r.provider_id = "native.ping";
                                         return b::ToolCallOutcome{std::move(r)};
                                     }});
        ir::ToolDefinition calc_def{
            "secret_calc",
            "Add two integers",
            {{"type", "object"},
             {"properties", {{"a", {{"type", "integer"}}}, {"b", {{"type", "integer"}}}}}}};
        opts.native_tools.push_back({b::ToolSchedule::serial,
                                     std::move(calc_def),
                                     "native:math.calc",
                                     "math",
                                     "Add two integers",
                                     {"math"},
                                     ex::Mode::indirect,
                                     [](b::ToolCallRequest const& req) {
                                         int sum = req.arguments["a"].get<int>() +
                                                   req.arguments["b"].get<int>();
                                         b::ToolCallResult r;
                                         r.result.value.call_id = req.call_id;
                                         r.result.value.name = req.tool_name;
                                         r.result.value.content = std::to_string(sum);
                                         r.result.value.ok = true;
                                         r.result.value.status = "ok";
                                         r.provider_id = "native.math";
                                         return b::ToolCallOutcome{std::move(r)};
                                     }});
        return opts;
    });

    check(round == 4 && saw_search && saw_man && saw_calc && saw_ping);
    check(out.outbox.size() == 1 && out.outbox[0].text == "Answer is 42 and pong:hello.");
    check(out.settlements.size() == 1 && out.settlements[0].kind == n::ExitKind::completed);
    auto restored = b::read_cold_restore(dir, descriptors());
    check(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
          restored.memory->records->index().keys.size() == 1);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// A facet whose tool declares context beside its result: the host hands the bodies on, untouched.
class ContextFacet final : public b::ToolFacet {
  public:
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept override {
        b::ToolFacetManifest m;
        m.generation = 1;
        m.dispatch.generation = 1;
        m.catalog.generation = 1;
        m.catalog.domains = "[]";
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
    b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest) noexcept override {
        b::ToolFacetInvokeReply rep;
        rep.transport_ok = true;
        rep.ok = true;
        rep.status = "ok";
        rep.content = "loaded; its manual follows in conversation context";
        rep.provider_id = "python.skill";
        rep.contexts.push_back({"MANUAL-BODY-7f3a: run the deploy checks.",
                                "skill_manual",
                                R"({"skill_id":"deploy-checks"})",
                                {"artifact-1"}});
        rep.contexts.push_back({"a second body", "skill_manual", "{}", {}});
        return rep;
    }
    bool lifecycle(b::ToolFacetLifecycleKind kind, std::string turn,
                   std::optional<n::channel::UserRoute> route,
                   n::channel::TaskDestinations) noexcept override {
        if (kind == b::ToolFacetLifecycleKind::begin_turn && turn == "ctx") {
            return route && route->endpoint == "origin" && route->channel == "socket" &&
                   route->scope == "exact" && route->reply_target == R"({"request_id":"one"})";
        }
        return !route;
    }
    bool settle_delivery(std::string, b::ToolFacetDeliveryAction) noexcept override {
        return true;
    }
};

void test_tool_declared_context_follows_the_batch(std::string const& lib_dir) {
    {
        // The host alone: what the facet declared reaches the invocation's outcome, whole and in order.
        uv_loop_t loop;
        check(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        options.facet = std::make_unique<ContextFacet>();
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, std::move(options)));
        std::optional<b::ToolCallResult> held;
        check(!host->begin_turn("ctx"));
        check(host->begin_turn(
            "ctx",
            n::channel::UserRoute{"origin", "socket", R"({"request_id":"one"})", "exact", {}}));
        check(host->submit_call(
                  {"ctx", "ctx-call", "facet_manual", ir::Json::object(), 0, {0, 1, 0}, true},
                  [&](b::ToolCallOutcome result) {
                      held = take<b::ToolCallResult>(std::move(result));
                  }) == n::Enqueue::queued);
        bool joined = false;
        host->quiesce([&] {
            joined = true;
            host.reset();
        });
        uv_run(&loop, UV_RUN_DEFAULT);
        check(joined && held.has_value() && held->contexts.size() == 2);
        check(held->contexts[0].content == "MANUAL-BODY-7f3a: run the deploy checks." &&
              held->contexts[0].semantic_kind == "skill_manual");
        check(held->contexts[0].metadata_payload == R"({"skill_id":"deploy-checks"})" &&
              held->contexts[0].artifacts.size() == 1 &&
              held->contexts[0].artifacts[0] == "artifact-1");
        check(held->contexts[1].content == "a second body" && held->contexts[1].artifacts.empty());
        check(uv_loop_close(&loop) == 0);
    }

    // The whole turn: two calls in one batch, the first declaring context, the second none.
    auto dir = make_temp_dir("tool-context");
    int round = 0;
    bool followed = false;
    LoopbackModelServer server([&](std::string const& body) {
        ++round;
        if (round == 1)
            return completion_calls("cmpl-1",
                                    {{"c1", "native_manual", R"({"name":"deploy-checks"})"},
                                     {"c2", "native_ping", R"({"msg":"hello"})"}});
        if (round == 2) {
            check(body.find("fixture-background-id") == std::string::npos);
            // On the user's side, after every result of its batch, before anything the model says next.
            auto parsed = ir::parse_json(body);
            check(std::holds_alternative<ir::Json>(parsed));
            auto const& messages = std::get<ir::Json>(parsed)["messages"];
            check(messages.is_array() && messages.size() >= 5);
            auto const& context = messages[messages.size() - 1];
            // The wire carries a user message's content as typed parts, or as one string.
            std::string shown;
            if (context["content"].is_string())
                shown = context["content"].get<std::string>();
            else
                for (auto const& part : context["content"])
                    shown += part["text"].get<std::string>();
            followed = context["role"] == "user" &&
                       shown.find("MANUAL-BODY-7f3a") != std::string::npos &&
                       messages[messages.size() - 2]["role"] == "tool" &&
                       messages[messages.size() - 3]["role"] == "tool" &&
                       messages[messages.size() - 4]["role"] == "assistant";
            return completion_text("cmpl-2", "Manual read.");
        }
        return completion_text("cmpl-late", "");
    });

    auto out = run_with_host(lib_dir, dir, server.url(), [](std::thread::id) {
        b::NativeToolHostOptions opts;
        ir::ToolDefinition manual_def{
            "native_manual",
            "Load a manual",
            {{"type", "object"}, {"properties", {{"name", {{"type", "string"}}}}}}};
        opts.native_tools.push_back(
            {b::ToolSchedule::serial,
             std::move(manual_def),
             "native:skill.manual",
             "skill",
             "Load a manual",
             {"skill"},
             ex::Mode::direct,
             [](b::ToolCallRequest const& req) {
                 b::ToolCallResult r;
                 r.result.value.call_id = req.call_id;
                 r.result.value.name = req.tool_name;
                 r.result.value.content = "loaded; its manual follows in conversation context";
                 r.result.value.ok = true;
                 r.result.value.status = "ok";
                 r.provider_id = "native.skill";
                 r.contexts.push_back({"MANUAL-BODY-7f3a: run the deploy checks.",
                                       "skill_manual",
                                       R"({"skill_id":"deploy-checks"})",
                                       {},
                                       "fixture-background-id"});
                 return b::ToolCallOutcome{std::move(r)};
             }});
        ir::ToolDefinition ping_def{
            "native_ping",
            "Ping directly",
            {{"type", "object"}, {"properties", {{"msg", {{"type", "string"}}}}}}};
        opts.native_tools.push_back({b::ToolSchedule::serial,
                                     std::move(ping_def),
                                     "native:net.ping",
                                     "net",
                                     "Direct ping",
                                     {"net"},
                                     ex::Mode::direct,
                                     [](b::ToolCallRequest const& req) {
                                         b::ToolCallResult r;
                                         r.result.value.call_id = req.call_id;
                                         r.result.value.name = req.tool_name;
                                         r.result.value.content =
                                             "pong:" + req.arguments["msg"].get<std::string>();
                                         r.result.value.ok = true;
                                         r.result.value.status = "ok";
                                         r.provider_id = "native.ping";
                                         return b::ToolCallOutcome{std::move(r)};
                                     }});
        return opts;
    });

    check(round == 2 && followed);
    // A result read before producer publication leaves a consumed placeholder.
    sqlite3* inbox{};
    check(sqlite3_open_v2((dir + "/data/background-inbox.sqlite3").c_str(), &inbox,
                          SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* receipt{};
    check(
        sqlite3_prepare_v2(
            inbox,
            "SELECT consumed FROM results WHERE workflow_id='fixture-background-id' AND payload='{}'",
            -1, &receipt, nullptr) == SQLITE_OK);
    check(sqlite3_step(receipt) == SQLITE_ROW && sqlite3_column_int(receipt, 0) == 1);
    check(sqlite3_finalize(receipt) == SQLITE_OK && sqlite3_close(inbox) == SQLITE_OK);
    check(out.outbox.size() == 1 && out.outbox[0].text == "Manual read.");
    check(out.settlements.size() == 1 && out.settlements[0].kind == n::ExitKind::completed);
    // It is in the record: one message for the one body, the accepted call its source, the tool's own metadata kept.
    auto restored = b::read_cold_restore(dir, descriptors());
    check(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
          restored.memory->records->index().keys.size() == 1);
    auto const id = restored.memory->records->index().keys[0].id;
    auto key = restored.memory->records->lookup(id);
    check(key.outcome.code == h::TableCode::ok);
    auto series = restored.memory->records->read_messages(id, key.token);
    auto* messages = std::get_if<h::MessageSeries>(&series);
    check(messages != nullptr);
    ir::Message const* context = nullptr;
    std::size_t contexts = 0, results = 0;
    auto const& view = **messages;
    for (auto it = view.begin(); it != view.end(); ++it) {
        auto const* message = *it;
        if (message->message_id.rfind("tool-context:", 0) == 0) {
            ++contexts;
            context = message;
        }
        for (auto const& part : message->parts)
            if (std::holds_alternative<ir::ToolResult>(part))
                ++results;
    }
    check(contexts == 1 && results == 2 && context);
    check(context->role == ir::Role::user && context->semantic_kind == "skill_manual");
    check(context->message_id == "tool-context:c1:0");
    auto* text = std::get_if<ir::Text>(&context->parts[0]);
    check(text && text->text == "MANUAL-BODY-7f3a: run the deploy checks." &&
          context->parts.size() == 1);
    check(context->metadata.is_object() && context->metadata["skill_id"] == "deploy-checks" &&
          !context->metadata.contains("source_tool_call_id"));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_async_facet_worker_delivery_and_truncation(std::string const& lib_dir) {
    auto dir = make_temp_dir("async-facet");
    struct Stats {
        std::atomic<bool> ran_off_loop{false};
        std::atomic<int> committed{0}, acked{0}, began{0}, sealed{0}, ended{0}, aborted{0},
            destroyed{0};
        bool transport_ok = true, commit_ok = true, abort_ok = true, deferred = false;
        std::thread::id worker_thread{};
        std::atomic<unsigned> invocations{0};
        b::ToolReplyOwner pending;
        std::atomic<bool> same_worker{true};
    } stats;

    class MockFacet final : public b::ToolFacet {
        std::thread::id loop_thread_;
        Stats& stats_;

      public:
        MockFacet(std::thread::id t, Stats& s) : loop_thread_(t), stats_(s) {}
        ~MockFacet() override {
            check(std::this_thread::get_id() == loop_thread_);
            stats_.destroyed.fetch_add(1);
        }
        std::variant<b::ToolFacetManifest, std::string> describe() noexcept override {
            b::ToolFacetManifest m;
            m.generation = 1;
            m.dispatch.generation = 1;
            m.catalog.generation = 1;
            m.catalog.domains = "[]";
            ir::ToolDefinition def{"big_facet", "Returns large text", {{"type", "object"}}};
            m.provider_tools.push_back(def);
            m.success_hints["big_facet"] = {{"absent", "Not mounted."},
                                            {"inspect", "Inspect the retained data."}};
            m.dispatch.bindings.push_back({"plugin:inspect", std::string(ex::singleton), 2});
            m.dispatch.aliases.push_back(
                {"inspect", "plugin:inspect", ex::Mode::indirect, false, 2});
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
            m.dispatch.aliases.push_back(
                {"big_facet", "plugin:big.read", ex::Mode::direct, true, 1});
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
        void start(b::ToolFacetInvokeRequest req, b::ToolReplyOwner reply) noexcept override {
            if (req.call_id == "delayed") {
                check(!stats_.pending);
                stats_.pending = std::move(reply);
                return;
            }
            if (req.call_id == "inline-twice") {
                req.call_id.assign("no-delivery");
                reply->finish(invoke(std::move(req)));
                reply->finish({});
                return;
            }
            b::ToolFacet::start(std::move(req), std::move(reply));
        }
        b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest req) noexcept override {
            if (req.call_id == "cf1")
                check(req.arguments_json == R"({"msg":"中文"})");
            if (std::this_thread::get_id() != loop_thread_)
                stats_.ran_off_loop.store(true, std::memory_order_release);
            auto current = std::this_thread::get_id();
            if (stats_.worker_thread == std::thread::id{})
                stats_.worker_thread = current;
            else if (stats_.worker_thread != current)
                stats_.same_worker.store(false);
            stats_.invocations.fetch_add(1);
            b::ToolFacetInvokeReply rep;
            rep.transport_ok = stats_.transport_ok;
            rep.ok = true;
            rep.status = "ok";
            rep.content = "HEAD-" + std::string(400, 'X') + "-TAIL";
            rep.provider_id = "mock.facet";
            if (req.call_id == "cf1")
                rep.model_metadata_json = R"({"details":{"page":1}})";
            if (req.call_id == "cf-fail") {
                rep.ok = false;
                rep.status = "error";
                rep.receipt = b::InvocationReceipt{b::InvocationKind::failed, ir::Effect::unknown,
                                                   ex::Retry::reconcile_first};
                rep.model_metadata_json =
                    R"({"code":"transport","error":"The response was lost.","details":{"field":"workspace_root"},"recovery":"Inspect the workspace before retrying."})";
            } else if (req.call_id == "cf-hint") {
                rep.model_metadata_json =
                    R"({"affordances":[{"tool":"big_facet","arguments":{},"reason":"Read the next page."}]})";
            } else if (req.call_id != "no-delivery")
                rep.delivery_token = "tok-" + req.call_id;
            return rep;
        }
        bool lifecycle(b::ToolFacetLifecycleKind kind, std::string,
                       std::optional<n::channel::UserRoute>,
                       n::channel::TaskDestinations) noexcept override {
            if (kind == b::ToolFacetLifecycleKind::begin_turn)
                stats_.began.fetch_add(1);
            else if (kind == b::ToolFacetLifecycleKind::seal_batch)
                stats_.sealed.fetch_add(1);
            else if (kind == b::ToolFacetLifecycleKind::end_turn)
                stats_.ended.fetch_add(1);
            return true;
        }
        bool asynchronous_delivery() const noexcept override {
            return stats_.deferred;
        }
        void start_delivery(std::string token, b::ToolFacetDeliveryAction action,
                            b::FacetReplyOwner<int> done) noexcept override {
            check(stats_.worker_thread == std::this_thread::get_id());
            check(!stats_.destroyed.load());
            done->finish(settle_delivery(std::move(token), action) ? 0 : 1);
        }
        bool settle_delivery(std::string, b::ToolFacetDeliveryAction action) noexcept override {
            if (action == b::ToolFacetDeliveryAction::commit) {
                stats_.committed.fetch_add(1);
                return stats_.commit_ok;
            } else if (action == b::ToolFacetDeliveryAction::acknowledge)
                stats_.acked.fetch_add(1);
            else if (action == b::ToolFacetDeliveryAction::abort) {
                stats_.aborted.fetch_add(1);
                return stats_.abort_ok;
            }
            return true;
        }
    };

    int round = 0;
    bool saw_truncated = false, saw_unknown_err = false, saw_metadata = false;
    LoopbackModelServer server([&](std::string const& body) {
        ++round;
        if (round == 1)
            return completion_calls("f1", {{"cf1", "big_facet", R"({"msg":"中文"})"},
                                           {"cf2", "ghost_tool", "{}"},
                                           {"cf-fail", "big_facet", "{}"},
                                           {"cf-hint", "big_facet", "{\"page\":2}"}});
        saw_metadata = body.find("workspace_root") != std::string::npos &&
                       body.find("reconcile_first") != std::string::npos &&
                       body.find("Inspect the workspace before retrying.") != std::string::npos &&
                       body.find("Read the next page.") != std::string::npos;
        auto advice = body.find("Inspect the workspace before retrying.");
        check(advice != std::string::npos &&
              body.find("Inspect the workspace before retrying.", advice + 1) == std::string::npos);
        check(body.find("The response was lost.") < advice);
        auto wire = ir::Json::parse(body, nullptr, false);
        check(wire.is_object() && wire.contains("messages"));
        unsigned hints = 0;
        for (auto const& message : wire["messages"]) {
            if (message.value("role", "") != "tool")
                continue;
            auto const& parts = message["content"];
            check(parts.is_array() && parts.size() == 1 && parts[0]["text"].is_string());
            auto content = parts[0]["text"].get<std::string>();
            constexpr std::string_view marker = "\n\nTool result metadata: ";
            auto pos = content.find(marker);
            if (pos == std::string::npos)
                continue;
            check(content.find(marker, pos + 1) == std::string::npos);
            auto meta = ir::Json::parse(content.substr(pos + marker.size()), nullptr, false);
            check(meta.is_object());
            if (meta.contains("next_tool_hints")) {
                ++hints;
                check(message["tool_call_id"] == "cf1" && meta["details"]["page"] == 1 &&
                      meta["next_tool_hints"][0]["name"] == "inspect");
                check(meta["next_tool_hints"].size() == 1);
                check(meta["next_tool_hints"][0]["signature"] ==
                      R"hint(call_tool(name="inspect", args={path: string, limit?: integer}))hint");
                check(content.substr(0, pos).find("[truncated by native execution]") !=
                      std::string::npos);
            }
        }
        check(hints == 1);
        saw_truncated = body.find("HEAD-") != std::string::npos &&
                        body.find("-TAIL") != std::string::npos &&
                        body.find("[truncated by native execution]") != std::string::npos;
        saw_unknown_err = body.find("unknown_tool") != std::string::npos;
        return completion_text("f2", "Handled facet and unknown tool.");
    });

    auto out = run_with_host(lib_dir, dir, server.url(), [&](std::thread::id loop_tid) {
        b::NativeToolHostOptions opts;
        opts.facet = std::make_unique<MockFacet>(loop_tid, stats);
        opts.max_inline_chars = 128;
        return opts;
    });

    check(round == 2 && saw_truncated && saw_unknown_err && saw_metadata);
    check(stats.ran_off_loop.load());
    check(stats.committed.load() == 1 && stats.acked.load() == 1);
    check(stats.began.load() == 1 && stats.sealed.load() == 1 && stats.ended.load() == 1);
    check(out.outbox.size() == 1 && out.outbox[0].text == "Handled facet and unknown tool.");
    {
        Stats reused;
        uv_loop_t loop;
        check(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        options.facet = std::make_unique<MockFacet>(std::this_thread::get_id(), reused);
        options.snapshot_root = dir + "/not-a-directory";
        int occupied = ::open(options.snapshot_root.c_str(), O_CREAT | O_WRONLY | O_EXCL, 0600);
        check(occupied >= 0 && ::close(occupied) == 0);
        options.max_inline_chars = 128;
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, std::move(options)));
        unsigned completed = 0;
        for (unsigned index = 0; index < 6; ++index) {
            if (index == 3)
                check(::unlink((dir + "/not-a-directory").c_str()) == 0);
            check(host->submit_call(
                      {"reuse",
                       "reuse-" + std::to_string(index),
                       "big_facet",
                       ir::Json::object(),
                       index,
                       {0, 1, 0},
                       true},
                      [&](b::ToolCallOutcome result) {
                          auto value = take<b::ToolCallResult>(std::move(result));
                          auto const& refs = value.result.value.snapshot_refs;
                          if (index < 3) {
                              check(refs.empty() && value.result.value.ok &&
                                    value.result.value.content.find("snapshot unavailable") !=
                                        std::string::npos);
                              check(value.commit_delivery() && value.acknowledge());
                          } else {
                              check(refs.size() == 1 && refs.front().origin_call_id ==
                                                            "reuse-" + std::to_string(index));
                              auto path = refs.front().path;
                              check(::access(path.c_str(), F_OK) == 0);
                              if (index == 4) {
                                  check(::unlink(path.c_str()) == 0);
                                  check(!value.commit_delivery());
                              }
                              if (index == 5) {
                                  check(value.commit_delivery() && value.acknowledge());
                                  check(!value.abort_delivery() &&
                                        ::access(path.c_str(), F_OK) == 0);
                              } else {
                                  check(value.abort_delivery());
                                  check(::access(path.c_str(), F_OK) != 0 && errno == ENOENT);
                              }
                          }
                          ++completed;
                      }) == n::Enqueue::queued);
            uv_run(&loop, UV_RUN_DEFAULT);
            check(completed == index + 1);
        }
        bool joined = false;
        host->quiesce([&] { joined = true; });
        check(joined && reused.destroyed.load() == 1);
        check(reused.committed == 4 && reused.acked == 4 && reused.aborted == 2);
        check(reused.invocations.load() == 6 && reused.same_worker.load() &&
              reused.ran_off_loop.load());
        host.reset();
        check(uv_loop_close(&loop) == 0);
    }
    // Both requests use one physical worker. Receiving the second reply
    // proves that the first submission has returned. Its port alone keeps
    // the original generation pinned while the owner is quiescing.
    for (bool drop : {false, true}) {
        Stats delayed;
        uv_loop_t loop;
        check(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        options.facet = std::make_unique<MockFacet>(std::this_thread::get_id(), delayed);
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, std::move(options)));
        unsigned calls = 0;
        bool barrier = false, joined = false;
        check(host->submit_call(
                  {"reply", "delayed", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                  [&](b::ToolCallOutcome value) {
                      check(barrier && !joined && calls == 0);
                      ++calls;
                      if (drop) {
                          auto fault = take<n::Fault>(std::move(value));
                          check(fault.kind == n::FaultKind::transport &&
                                fault.extent == n::Extent::uncertain);
                          check(fault.diagnostic == "tool completion missing or malformed");
                      } else {
                          auto out = take<b::ToolCallResult>(std::move(value));
                          check(out.result.value.ok && out.result.value.content == "late");
                      }
                  }) == n::Enqueue::queued);
        check(host->submit_call(
                  {"reply", "inline-twice", "big_facet", ir::Json::object(), 1, {0, 1, 0}, true},
                  [&](b::ToolCallOutcome value) {
                      check(!barrier && !joined &&
                            take<b::ToolCallResult>(std::move(value)).result.value.ok);
                      barrier = true;
                  }) == n::Enqueue::queued);
        while (!barrier)
            check(uv_run(&loop, UV_RUN_ONCE) != 0);
        check(delayed.pending && calls == 0);
        host->quiesce([&] {
            check(!joined && calls == 1 && delayed.destroyed.load() == 1);
            joined = true;
        });
        check(!joined && delayed.destroyed.load() == 0);
        if (!drop) {
            b::ToolFacetInvokeReply value;
            value.transport_ok = true;
            value.ok = true;
            value.status = "ok";
            value.content = "late";
            delayed.pending->finish(std::move(value));
        } else
            delayed.pending.reset();
        uv_run(&loop, UV_RUN_DEFAULT);
        check(calls == 1 && joined);
        // A spent port may outlive the job. Never touch its retired mailbox.
        if (!drop) {
            delayed.pending->finish({});
            delayed.pending.reset();
        }
        host.reset();
        check(uv_loop_close(&loop) == 0);
    }
    // Exercise physical completion independently of a live dialogue owner:
    // destruction before callback, missing consumer, and failed transport.
    for (bool deferred : {false, true})
        for (int mode = 0; mode < 5; ++mode) {
            Stats retired;
            retired.deferred = deferred;
            retired.transport_ok = mode < 2;
            retired.abort_ok = mode != 3;
            uv_loop_t loop;
            check(uv_loop_init(&loop) == 0);
            b::NativeToolHostOptions options;
            options.facet = std::make_unique<MockFacet>(std::this_thread::get_id(), retired);
            auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
                b::NativeToolExecutionHost::create(&loop, std::move(options)));
            unsigned callbacks = 0;
            std::function<void(b::ToolCallOutcome)> done;
            if (mode != 1)
                done = [&](b::ToolCallOutcome value) {
                    ++callbacks;
                    auto failure = take<n::Fault>(std::move(value));
                    check(failure.kind == n::FaultKind::transport);
                    if (mode == 3)
                        check(failure.diagnostic.find("delivery abort failed") !=
                              std::string::npos);
                };
            check(host->submit_call({"retirement",
                                     "retired-call",
                                     "big_facet",
                                     ir::Json::object(),
                                     0,
                                     {0, 1, 0},
                                     true},
                                    std::move(done)) == n::Enqueue::queued);
            bool joined = false;
            if (mode == 0)
                host.reset();
            if (mode == 4) {
                host->quiesce([&] {
                    check(callbacks == 1 && retired.destroyed.load() == 1);
                    joined = true;
                    host.reset();
                });
                check(!joined);
                check(
                    host->submit_call(
                        {"late", "late-call", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                        {}) == n::Enqueue::closed);
            }
            uv_run(&loop, UV_RUN_DEFAULT);
            check(joined == (mode == 4));
            check(callbacks == (mode >= 2 ? 1u : 0u));
            check(retired.aborted.load() == 1 && retired.committed.load() == 0 &&
                  retired.acked.load() == 0);
            host.reset();
            check(retired.destroyed.load() == 1);
            check(uv_loop_close(&loop) == 0);
        }

    // A plain result may outlive the host. The job owns the only physical
    // admission until libuv close, even when quiesce starts inside finish.
    {
        Stats plain;
        uv_loop_t loop;
        check(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        options.facet = std::make_unique<MockFacet>(std::this_thread::get_id(), plain);
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, std::move(options)));
        std::optional<b::ToolCallResult> held;
        unsigned joined = 0;
        check(host->submit_call(
                  {"plain", "no-delivery", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                  [&](b::ToolCallOutcome result) {
                      held = take<b::ToolCallResult>(std::move(result));
                      check(!held->commit_delivery && !held->abort_delivery && !held->acknowledge);
                      host->quiesce([&] {
                          check(plain.destroyed.load() == 1);
                          ++joined;
                          host.reset();
                      });
                      check(!joined && plain.destroyed.load() == 0);
                  }) == n::Enqueue::queued);
        uv_run(&loop, UV_RUN_DEFAULT);
        check(joined == 1 && !host && held && held->result.value.ok);
        held.reset();
        check(plain.invocations.load() == 1 && plain.acked.load() == 0 &&
              plain.aborted.load() == 0);
        check(uv_loop_close(&loop) == 0);
    }

    for (bool deferred : {false, true}) {
        for (bool accepted : {false, true}) {
            Stats retained;
            retained.commit_ok = accepted;
            retained.deferred = deferred;
            uv_loop_t loop;
            check(uv_loop_init(&loop) == 0);
            b::NativeToolHostOptions options;
            options.facet = std::make_unique<MockFacet>(std::this_thread::get_id(), retained);
            auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
                b::NativeToolExecutionHost::create(&loop, std::move(options)));
            std::optional<b::ToolCallResult> held;
            check(host->submit_call({"retained",
                                     "retained-call",
                                     "big_facet",
                                     ir::Json::object(),
                                     0,
                                     {0, 1, 0},
                                     true},
                                    [&](b::ToolCallOutcome result) {
                                        held = take<b::ToolCallResult>(std::move(result));
                                    }) == n::Enqueue::queued);
            bool joined = false;
            host->quiesce([&] {
                check(retained.destroyed.load() == 1);
                joined = true;
                host.reset();
            });
            uv_run(&loop, UV_RUN_DEFAULT);
            check(held.has_value() && !joined && retained.destroyed.load() == 0);
            using Action = b::ToolFacetDeliveryAction;
            if (deferred) {
                auto dispatch = held->physical_delivery;
                held.reset();
                bool committed = false, acknowledged = false;
                unsigned denied = 0;
                auto reject = [&](bool ok) {
                    check(!ok);
                    ++denied;
                };
                dispatch(Action::acknowledge, reject);
                dispatch(Action::commit, [&](bool ok) {
                    check(ok == accepted);
                    committed = true;
                });
                dispatch(Action::commit, reject);
                dispatch(Action::abort, reject);
                dispatch(Action::acknowledge, reject);
                check(denied == 4);
                uv_run(&loop, UV_RUN_DEFAULT);
                check(committed && !joined);
                auto last = dispatch;
                dispatch = {};
                host.reset();
                last(Action::commit, reject);
                last(accepted ? Action::abort : Action::acknowledge, reject);
                auto terminal = accepted ? Action::acknowledge : Action::abort;
                last(terminal, [&](bool ok) {
                    check(!joined && !retained.destroyed.load());
                    acknowledged = ok;
                });
                last(terminal, reject);
                check(denied == 7);
                // Only the queued terminal job will pin the retired generation.
                last = {};
                check(!joined && !retained.destroyed.load());
                uv_run(&loop, UV_RUN_DEFAULT);
                check(acknowledged);
            } else {
                check(!held->acknowledge());
                check(held->commit_delivery() == accepted);
                check(!held->commit_delivery());
                check(!(accepted ? held->abort_delivery : held->acknowledge)());
                auto acknowledge = accepted ? held->acknowledge : held->abort_delivery;
                held.reset();
                check(!joined);
                check(acknowledge() && !acknowledge());
                acknowledge = {};
            }
            check(retained.committed.load() == 1 && retained.acked.load() == int(accepted));
            check(joined && retained.destroyed.load() == 1 &&
                  retained.aborted.load() == int(!accepted));
            check(uv_loop_close(&loop) == 0);
        }
    }
    // Drop every callback while quiescing, including the case in which
    // the queued commit is the only remaining owner. A successful commit
    // preserves the spill. All other paths must remove it before retirement.
    for (bool deferred : {false, true}) {
        for (auto commit :
             {std::optional<bool>{}, std::optional<bool>{false}, std::optional<bool>{true}}) {
            Stats dropped;
            dropped.deferred = deferred;
            dropped.commit_ok = commit.value_or(false);
            uv_loop_t loop;
            check(uv_loop_init(&loop) == 0);
            b::NativeToolHostOptions options;
            options.facet = std::make_unique<MockFacet>(std::this_thread::get_id(), dropped);
            options.max_inline_chars = 128;
            options.snapshot_root = dir + "/drop";
            auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
                b::NativeToolExecutionHost::create(&loop, std::move(options)));
            std::optional<b::ToolCallResult> held;
            check(host->submit_call(
                      {"drop", "dropped", "big_facet", ir::Json::object(), 0, {0, 1, 0}, true},
                      [&](b::ToolCallOutcome result) {
                          held = take<b::ToolCallResult>(std::move(result));
                      }) == n::Enqueue::queued);
            uv_run(&loop, UV_RUN_DEFAULT);
            check(held && held->result.value.snapshot_refs.size() == 1);
            auto path = held->result.value.snapshot_refs.front().path;
            bool joined = false;
            host->quiesce([&] {
                check(dropped.destroyed.load() == 1);
                check(dropped.aborted.load() == int(!dropped.commit_ok));
                check(dropped.acked.load() == int(dropped.commit_ok));
                joined = true;
                host.reset();
            });
            auto copy = *held;
            held.reset();
            check(!joined && ::access(path.c_str(), F_OK) == 0 && !dropped.aborted.load());
            bool received = false;
            if (commit)
                copy.settle(b::ToolFacetDeliveryAction::commit, [&](bool ok) {
                    check(ok == *commit && !joined);
                    received = true;
                });
            copy = {};
            if (deferred)
                check(!joined);
            uv_run(&loop, UV_RUN_DEFAULT);
            check(joined && received == commit.has_value() &&
                  dropped.committed.load() == int(commit.has_value()));
            check((::access(path.c_str(), F_OK) == 0) == dropped.commit_ok);
            check(uv_loop_close(&loop) == 0);
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_snapshot_spill_and_native_read_result_snapshot(std::string const& lib_dir) {
    auto dir = make_temp_dir("snapshot-spill");
    auto snap_dir = (std::filesystem::path(dir) / "data/result-snapshots").string();
    const std::string payload =
        "中😀" + std::string(199, 'A') + "-SECRET_MIDDLE_TOKEN-" + std::string(200, 'Z') + "-END";
    int round = 0;
    std::string captured_id;
    bool saw_secret_middle = false;
    bool saw_traversal_rejected = false;

    LoopbackModelServer server([&](std::string const& body) {
        ++round;
        if (round == 1) {
            auto parsed = ir::parse_json(body);
            check(std::holds_alternative<ir::Json>(parsed));
            auto const& tools = std::get<ir::Json>(parsed)["tools"];
            check(tools.is_array() && tools.size() == 2); // big_dump + read_result_snapshot
            return completion_calls("sp-1", {{"cs1", "big_dump", "{}"}});
        }
        if (round == 2) {
            auto wire = ir::Json::parse(body, nullptr, false);
            check(wire.is_object() && wire.contains("messages"));
            auto const& receipt = wire["messages"].back()["content"][0]["text"];
            check(receipt.is_string());
            auto const& text = receipt.get_ref<std::string const&>();
            check(text.starts_with("中😀"));
            check(text.find("\n[spilled snapshot_id=") ==
                  180 - 2 + std::string_view("中😀").size());
            check(text.find("call read_result_snapshot to inspect]") != std::string::npos);
            auto key = body.find("snapshot_id=\\\"");
            check(key != std::string::npos);
            key += 14;
            auto end = body.find("\\\"", key);
            check(end != std::string::npos);
            captured_id = body.substr(key, end - key);
            check(captured_id.size() == 32 &&
                  captured_id.find_first_not_of("0123456789abcdef") == std::string::npos);
            check(body.find("snapshot_refs") == std::string::npos);
            check(body.find("SECRET_MIDDLE_TOKEN") ==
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
                  R"({"snapshot_id":")" + captured_id + R"(","private_misspelled_offset":195})"}});
        }
        unsigned invalid = 0;
        for (std::size_t pos = 0; (pos = body.find("invalid_arguments", pos)) != std::string::npos;
             ++pos)
            ++invalid;
        check(invalid == 5);
        check(body.find("offset must be a nonnegative integer") != std::string::npos);
        check(body.find("limit must be an integer from 1 to 32768") != std::string::npos);
        check(body.find("unexpected argument; accepted fields: snapshot_id, offset, limit") !=
              std::string::npos);
        auto first = body.find("invalid_utf8_boundary");
        check(first != std::string::npos &&
              body.find("invalid_utf8_boundary", first + 1) != std::string::npos);
        check(body.find(R"(\"content\":\"中\")") != std::string::npos);
        check(body.find(R"(\"content\":\"😀\")") != std::string::npos);
        saw_secret_middle = body.find("SECRET_MIDDLE_TOKEN") != std::string::npos;
        saw_traversal_rejected = body.find("invalid_snapshot_id") != std::string::npos;
        return completion_text("sp-3", "Read spilled token cleanly.");
    });

    auto out = run_with_host(lib_dir, dir, server.url(), [&](std::thread::id) {
        b::NativeToolHostOptions opts;
        opts.snapshot_root = snap_dir;
        opts.max_inline_chars = 180;
        ir::ToolDefinition dump_def{"big_dump", "Emit oversized payload", {{"type", "object"}}};
        opts.native_tools.push_back({b::ToolSchedule::serial,
                                     std::move(dump_def),
                                     "native:io.dump",
                                     "io",
                                     "Dump data",
                                     {"io"},
                                     ex::Mode::direct,
                                     [payload](b::ToolCallRequest const& req) {
                                         b::ToolCallResult r;
                                         r.result.value.call_id = req.call_id;
                                         r.result.value.name = req.tool_name;
                                         r.result.value.content = payload;
                                         r.result.value.ok = true;
                                         r.result.value.status = "ok";
                                         r.provider_id = "native.dump";
                                         return b::ToolCallOutcome{std::move(r)};
                                     }});
        return opts;
    });

    check(round == 3 && !captured_id.empty() && saw_secret_middle && saw_traversal_rejected);
    check(out.outbox.size() == 1 && out.outbox[0].text == "Read spilled token cleanly.");
    auto restored = b::read_cold_restore(dir, descriptors());
    check(restored.code == b::ColdRestoreCode::prepared && restored.memory);
    auto shell = p::decode_value(restored.module_shell);
    check(shell.failure.ok());
    auto refs = shell.value["modules"]["execution"]["payload"]["result_snapshots"]["refs"];
    check(refs.size() == 1);
    ir::SnapshotRef captured_ref{captured_id,
                                 snap_dir + "/" + captured_id + ".txt",
                                 "18dddc2bca7538080ba73116e9b6f06580da6227226aedd43e602dc25b20ab3f",
                                 payload.size(),
                                 "cs1",
                                 "full"};
    auto expected = b::snapshot_row(&captured_ref);
    check(refs[0] == expected);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

std::string shape_tool_call_reply(std::string const& shape) {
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

std::string shape_final_text_reply(std::string const& shape, std::string const& text) {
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

void test_all_four_shapes_active_tool_roundtrip(std::string const& lib_dir) {
    for (std::string const& shape :
         {"openai_completion", "openai_response", "anthropic_messages", "gemini_interactions"}) {
        auto dir = make_temp_dir("shape-" + shape);
        int round = 0;
        bool saw_tool_result = false;
        LoopbackModelServer server([&](std::string const& body) {
            ++round;
            if (round == 1) {
                check(body.find("shape_echo") != std::string::npos);
                return shape_tool_call_reply(shape);
            }
            saw_tool_result = body.find("shape-ok:") != std::string::npos &&
                              body.find("call_shape_1") != std::string::npos;
            return shape_final_text_reply(shape, "Shape " + shape + " tool roundtrip OK.");
        });

        auto out = run_with_host(
            lib_dir, dir, server.url(),
            [shape](std::thread::id) {
                b::NativeToolHostOptions opts;
                ir::ToolDefinition def{
                    "shape_echo",
                    "Echo across shapes",
                    {{"type", "object"}, {"properties", {{"v", {{"type", "string"}}}}}}};
                opts.native_tools.push_back({b::ToolSchedule::serial,
                                             std::move(def),
                                             "native:shape.echo",
                                             "shape",
                                             "Shape echo",
                                             {"shape"},
                                             ex::Mode::direct,
                                             [shape](b::ToolCallRequest const& req) {
                                                 b::ToolCallResult r;
                                                 r.result.value.call_id = req.call_id;
                                                 r.result.value.name = req.tool_name;
                                                 r.result.value.content =
                                                     "shape-ok:" + shape + ":" +
                                                     req.arguments["v"].get<std::string>();
                                                 r.result.value.ok = true;
                                                 r.result.value.status = "ok";
                                                 r.provider_id = "native.shape";
                                                 return b::ToolCallOutcome{std::move(r)};
                                             }});
                return opts;
            },
            shape);

        if (round != 2 || !saw_tool_result || out.outbox.size() != 1) {
            std::cerr << "shape failed: " << shape << " round=" << round
                      << " saw=" << saw_tool_result << " diags=" << out.diagnostics.size() << "\n";
            for (auto const& d : out.diagnostics)
                std::cerr << "  diag: " << d.diagnostic << "\n";
        }
        check(round == 2 && saw_tool_result);
        check(out.outbox.size() == 1 &&
              out.outbox[0].text == "Shape " + shape + " tool roundtrip OK.");
        auto restored = b::read_cold_restore(dir, descriptors(shape));
        check(restored.code == b::ColdRestoreCode::prepared && restored.memory);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
}

// English-intent ranking through the legacy search rank manifest.
class RankedFacet final : public b::ToolFacet {
    // 0: no rank facts, 1: every tool ranked, 2: one tool left without a record.
    const int mode_;

  public:
    std::vector<b::ToolFacetManifest::TransformRoute> transforms;
    std::uint64_t generation = 1, dispatch_generation = 1, catalog_generation = 1,
                  rank_generation = 1;
    explicit RankedFacet(int mode) : mode_(mode) {}
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept override {
        b::ToolFacetManifest m;
        m.generation = generation;
        m.dispatch.generation = dispatch_generation;
        m.catalog.generation = catalog_generation;
        m.catalog.domains = "[]";
        auto add = [&](char const* alias, char const* canonical, char const* domain,
                       char const* description, bool direct) {
            if (direct)
                m.provider_tools.push_back({alias, description, {{"type", "object"}}});
            m.surface.rows.push_back({alias, std::string("sig-") + alias, direct ? alias : ""});
            m.dispatch.bindings.push_back(
                {canonical, std::string(ex::singleton), m.dispatch.bindings.size() + 1});
            m.dispatch.aliases.push_back({alias, canonical,
                                          direct ? ex::Mode::direct : ex::Mode::indirect, direct,
                                          m.dispatch.aliases.size() + 1});
            m.catalog.rows.push_back({alias,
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
        add("facet_math", "plugin:math.multiply", "math", "Multiplies two numbers", true);
        add("facet_weather", "plugin:weather.report", "weather", "Reports the weather forecast",
            false);
        m.transform_routes = transforms;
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
        m.search_rank = std::move(rank);
        return m;
    }
    b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest) noexcept override {
        b::ToolFacetInvokeReply reply;
        reply.transport_ok = true;
        reply.transform = b::ToolTransform{"summarize", "forecast", {65535, 2.0}};
        return reply;
    }
    bool lifecycle(b::ToolFacetLifecycleKind, std::string, std::optional<n::channel::UserRoute>,
                   n::channel::TaskDestinations) noexcept override {
        return true;
    }
    bool settle_delivery(std::string, b::ToolFacetDeliveryAction) noexcept override {
        return true;
    }
};

class ReloadFacet : public b::ToolFacet {
  public:
    static b::ToolFacetManifest manifest(std::uint64_t generation, bool weather) {
        auto m = take<b::ToolFacetManifest>(RankedFacet(0).describe());
        m.generation = m.catalog.generation = m.dispatch.generation = generation;
        m.success_hints["facet_math"] = {{"facet_weather", "Check the forecast."}};
        m.catalog.rows.back().contract =
            R"({"alias":"facet_weather","input_schema":{"type":"object"}})";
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
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept override {
        return manifest(1, true);
    }
    b::ToolFacetInvokeReply invoke(b::ToolFacetInvokeRequest req) noexcept override {
        b::ToolFacetInvokeReply reply;
        reply.transport_ok = true;
        if (req.call_id == "transform" && !req.transform) {
            reply.transform = b::ToolTransform{"summarize", "forecast"};
            return reply;
        }
        reply.ok = true;
        reply.content = std::to_string(req.generation);
        if (req.call_id == "hold")
            reply.delivery_token = "old-delivery";
        return reply;
    }
    bool lifecycle(b::ToolFacetLifecycleKind, std::string, std::optional<n::channel::UserRoute>,
                   n::channel::TaskDestinations) noexcept override {
        return true;
    }
    bool settle_delivery(std::string token, b::ToolFacetDeliveryAction) noexcept override {
        return token == "old-delivery";
    }
};

enum class ManagementFault { none, withdraw, contract, cleanup, remount };
class ManagedFacet final : public ReloadFacet {
    ManagementFault fault_;

  public:
    explicit ManagedFacet(ManagementFault fault) : fault_(fault) {}
    static b::ToolFacetManifest table(std::uint64_t gen, bool attached) {
        auto m = manifest(gen, attached);
        m.manageable = {"weather"};
        return m;
    }
    std::variant<b::ToolFacetManifest, std::string> describe() noexcept override {
        return table(1, true);
    }
    b::ToolBindingOutcome bindings(b::ToolBindingWork work) noexcept override {
        if (auto* release = std::get_if<b::ToolBindingRelease>(&work)) {
            if (fault_ == ManagementFault::cleanup && release->generation == 1)
                return std::string("cleanup failed");
            return b::ToolBindingReleased{release->generation};
        }
        auto change = std::get<b::ToolBindingChange>(std::move(work));
        check(change.provider == "pal.plugins_builtin.weather.native_tools");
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

void test_control_capture() {
    class Observation final : public ReloadFacet {
      public:
        std::variant<b::ToolFacetManifest, std::string> describe() noexcept override {
            auto value = manifest(1, true);
            value.manageable = {"weather"};
            value.service_deadline = true;
            value.controls.push_back({"weather", 0, 1, {}, {{"inspect", 1}}});
            return value;
        }
        int service_deadline(std::uint64_t generation,
                             n::channel::TaskDestinations) noexcept override {
            check(generation == 1);
            return 91;
        }
        std::string control(std::uint64_t generation, std::string wire) noexcept override {
            check(generation == 1);
            auto value = ir::Json::parse(wire, nullptr, false);
            if (value["operation"] == "parse" && value["text"] == "/run")
                return R"({"kind":"inspect","scope":"weather","args":{},"confirm":false,"text_endpoints":[null,"second"],"text_run":true})";
            if (value["operation"] == "parse")
                return R"({"kind":"inspect","scope":"weather","args":{},"confirm":false,"text_endpoints":[null,"second"]})";
            check(value["operation"] == "execute" && value["captures"].size() == 2 &&
                  wire.find("private-digest") == std::string::npos);
            check(value["captures"][0][0] == "first" && value["captures"][1][0] == "second");
            return R"({"replies":["observed"]})";
        }
    };
    for (auto mode : {"success", "stale", "shutdown", "denied", "busy", "loan-first", "loan-last",
                      "loan-refused"}) {
        std::string scenario = mode;
        uv_loop_t loop;
        check(!uv_loop_init(&loop));
        b::NativeToolHostOptions options;
        options.facet = std::make_unique<Observation>();
        options.installed_tool_plugins = {"weather"};
        options.publish_controls = [](b::PluginCommands, b::PluginPublishBarrier) {
            return b::PluginCommandReceipt{ex::GateCode::ok, 9};
        };
        options.resolve_action = [](b::PluginActionQuery) -> b::PluginActionResolution {
            return b::PluginActionDeclaration{"inspect", 1};
        };
        b::ControlTextJoin watch;
        options.control_text["weather"] = [&](b::ControlTextAccess access,
                                              b::ControlTextJoin done) -> int {
            check(access.endpoints.size() == 2 && access.token.size() == 32 &&
                  ::fcntl(access.reader, F_GETFD) >= 0);
            if (scenario == "loan-refused")
                return UV_EBUSY;
            watch = std::move(done);
            return 0;
        };
        b::ControlTextDone pending;
        if (scenario != "denied")
            options.control_captures["weather"] = [&](std::optional<std::string> name,
                                                      b::ControlTextDone done) {
                if (scenario == "busy")
                    return n::Enqueue::full;
                check(!pending && (!name || *name == "second"));
                pending = std::move(done);
                return n::Enqueue::queued;
            };
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, std::move(options)));
        int wake = 0;
        auto due = host->bind_deadline([](bool enabled) { check(enabled); });
        check(due({}, [&](int delay) { wake = delay; }) == n::Enqueue::queued);
        std::optional<b::PluginControlReply> reply;
        check(host->control_port()(b::PluginCommandCall{"weather", "inspect", 9, 1, 1, {}},
                                   scenario.starts_with("loan") ? "/run" : "/inspect",
                                   [&](b::PluginControlReply value) {
                                       check(!reply);
                                       reply.emplace(std::move(value));
                                   }) == n::Enqueue::queued);
        uv_run(&loop, UV_RUN_DEFAULT);
        check(wake == 91);
        bool drained = false;
        if (scenario == "denied" || scenario == "busy")
            check(reply && !reply->ok && !pending);
        else {
            check(!reply && pending);
            check(host->manage_plugin("weather", b::ToolPluginAction::reload,
                                      [](b::ToolPluginReceipt) { check(false); }) ==
                  n::Enqueue::full);
            std::exchange(pending, {})(
                b::ControlTextEndpoint{{1, 1, "first", "private-digest"}, "public-1"});
            check(!reply && pending);
            if (scenario == "shutdown") {
                host->quiesce([&] { drained = true; });
                check(!drained);
            }
            std::exchange(pending, {})(b::ControlTextEndpoint{
                {1, scenario == "stale" ? 2u : 1u, "second", "private-digest"}, "public-2"});
            if (scenario == "loan-first") {
                check(!reply && watch);
                std::exchange(watch, {})(b::ControlTextFault{"watcher failed"});
                check(!reply);
            }
            uv_run(&loop, UV_RUN_DEFAULT);
            if (scenario == "loan-last") {
                check(!reply && watch);
                check(host->manage_plugin("weather", b::ToolPluginAction::reload,
                                          [](b::ToolPluginReceipt) { check(false); }) ==
                      n::Enqueue::full);
                host->quiesce([&] { drained = true; });
                check(!drained);
                std::exchange(watch, {})(std::nullopt);
                check(drained);
            }
            check(reply && reply->ok == (scenario == "success" || scenario == "loan-last"));
            if (scenario == "loan-first")
                check(reply->text.find("watcher failed") != std::string::npos);
            if (reply->ok)
                check(reply->text == "observed");
        }
        if (!drained)
            host->quiesce([&] { drained = true; });
        check(drained);
        host.reset();
        check(!uv_loop_close(&loop));
    }
}

void test_plugin_management() {
    using Action = b::ToolPluginAction;
    for (auto fault : {ManagementFault::none, ManagementFault::withdraw, ManagementFault::contract,
                       ManagementFault::cleanup, ManagementFault::remount}) {
        uv_loop_t loop;
        check(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        options.facet = std::make_unique<ManagedFacet>(fault);
        options.installed_tool_plugins = {"weather"};
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, std::move(options)));
        check(host->begin_turn("live"));
        std::optional<b::ToolCallResult> old;
        check(host->submit_call(
                  {"live", "hold", "call_tool", {{"alias", "facet_weather"}}, 0, {0, 1, 0}, true},
                  [&](b::ToolCallOutcome value) {
                      old.emplace(take<b::ToolCallResult>(std::move(value)));
                  }) == n::Enqueue::queued);
        uv_run(&loop, UV_RUN_DEFAULT);
        check(old && old->commit_delivery());
        std::optional<b::ToolPluginReceipt> result;
        auto done = [&](b::ToolPluginReceipt value) {
            check(!result);
            result.emplace(std::move(value));
        };
        check(host->manage_plugin("weather", Action::reload, done) == n::Enqueue::queued);
        uv_run(&loop, UV_RUN_DEFAULT);
        bool refused = fault == ManagementFault::withdraw || fault == ManagementFault::contract;
        if (refused)
            check(result && !result->ok && !result->changed && !result->logical_unload_committed &&
                  result->attached && result->generation == 1);
        else
            check(!result && host->generation() == 2 && host->indirect_tool_count() == 0);
        check(old->acknowledge());
        old.reset();
        uv_run(&loop, UV_RUN_DEFAULT);
        check(result && result->ok == (fault == ManagementFault::none) &&
              result->diagnostic.empty() == result->ok);
        if (!refused)
            check(result->changed && result->logical_unload_committed &&
                  result->attached == result->ok && result->generation == (result->ok ? 3u : 2u));
        if (fault == ManagementFault::cleanup || fault == ManagementFault::remount ||
            fault == ManagementFault::contract) {
            result.reset();
            check(host->manage_plugin("weather",
                                      fault == ManagementFault::contract ? Action::reload
                                                                         : Action::attach,
                                      done) == n::Enqueue::queued);
            uv_run(&loop, UV_RUN_DEFAULT);
            if (fault == ManagementFault::cleanup)
                check(result && !result->ok && !result->attached && !result->changed &&
                      result->diagnostic == "cleanup failed");
            else
                check(result && result->ok && result->attached && result->generation == 4);
        }
        host->end_turn("live");
        bool joined = false;
        host->quiesce([&] { joined = true; });
        check(joined);
        host.reset();
        check(uv_loop_close(&loop) == 0);
    }
}
// Inject at SQLite's actual commit boundary. The commit hook vetoes
// before durability. A WAL hook can report failure after durability.
enum class PreferenceFault { rollback, durable, unavailable };
std::atomic<PreferenceFault> preference_fault{};
std::atomic<unsigned> preference_writes{};
int preference_extension(sqlite3* db, char**, const sqlite3_api_routines*) {
    if (preference_fault == PreferenceFault::rollback) {
        sqlite3_commit_hook(
            db,
            [](void*) -> int {
                ++preference_writes;
                return 1;
            },
            nullptr);
    } else {
        // SQLite installs its default WAL autocheckpoint after auto-extension
        // initialization. Install the fault when this connection executes SQL.
        sqlite3_trace_v2(
            db, SQLITE_TRACE_STMT,
            [](unsigned, void* context, void*, void*) -> int {
                sqlite3_wal_hook(
                    static_cast<sqlite3*>(context),
                    [](void*, sqlite3*, const char*, int) -> int {
                        ++preference_writes;
                        return SQLITE_IOERR;
                    },
                    nullptr);
                return 0;
            },
            db);
    }
    if (preference_fault == PreferenceFault::unavailable && preference_writes.load())
        sqlite3_set_authorizer(
            db,
            [](void*, int op, const char*, const char*, const char*, const char*) -> int {
                return op == SQLITE_READ ? SQLITE_DENY : SQLITE_OK;
            },
            nullptr);
    return SQLITE_OK;
}
void test_preference_observation() {
    using Action = b::ToolPluginAction;
    for (bool enabling : {false, true})
        for (auto fault :
             {PreferenceFault::rollback, PreferenceFault::durable, PreferenceFault::unavailable}) {
            auto dir = make_temp_dir("preference");
            auto path = dir + "/settings.db";
            sqlite3* db = nullptr;
            check(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
            check(
                sqlite3_exec(
                    db,
                    "PRAGMA journal_mode=WAL;CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT,updated_at TEXT);",
                    nullptr, nullptr, nullptr) == SQLITE_OK);
            check(sqlite3_close(db) == SQLITE_OK);
            uv_loop_t loop;
            check(!uv_loop_init(&loop));
            b::NativeToolHostOptions options;
            options.preference_database = path;
            options.installed_tool_plugins = {"weather"};
            if (enabling)
                options.default_disabled_tool_plugins = {"weather"};
            options.facet = std::make_unique<ManagedFacet>(ManagementFault::none);
            auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
                b::NativeToolExecutionHost::create(&loop, std::move(options)));
            auto request = [&](Action action) {
                std::optional<b::ToolPluginReceipt> result;
                check(host->manage_plugin("weather", action, [&](b::ToolPluginReceipt receipt) {
                    check(!result);
                    result.emplace(std::move(receipt));
                }) == n::Enqueue::queued);
                uv_run(&loop, UV_RUN_DEFAULT);
                check(result.has_value());
                return std::move(*result);
            };
            if (enabling) {
                auto disabled = request(Action::disable);
                check(disabled.ok && !disabled.attached && !disabled.enabled &&
                      disabled.generation == 2);
                // The missing row must resolve through this manifest's disabled default.
                check(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
                check(sqlite3_exec(db, "DELETE FROM pal_runtime_settings", nullptr, nullptr,
                                   nullptr) == SQLITE_OK);
                check(sqlite3_close(db) == SQLITE_OK);
            }
            const auto generation = enabling ? 3u : 2u;
            preference_fault = fault;
            preference_writes = 0;
            auto hook = reinterpret_cast<void (*)()>(preference_extension);
            check(sqlite3_auto_extension(hook) == SQLITE_OK);
            auto first = request(enabling ? Action::enable : Action::disable);
            check(!first.ok && first.preference_unknown && !first.reconciliation_only &&
                  first.changed && first.logical_unload_committed != enabling &&
                  first.attached == enabling && first.generation == generation);
            check(preference_writes == 1 &&
                  first.enabled == (fault == PreferenceFault::durable ? enabling : !enabling));
            if (fault == PreferenceFault::unavailable) {
                auto failed = request(Action::reload);
                check(!failed.ok && failed.reconciliation_only && failed.preference_unknown &&
                      !failed.changed && !failed.logical_unload_committed &&
                      failed.generation == generation);
                preference_fault = PreferenceFault::durable;
                auto observed = request(enabling ? Action::disable : Action::enable);
                check(!observed.ok && observed.reconciliation_only &&
                      !observed.preference_unknown && observed.enabled == enabling &&
                      !observed.changed && observed.attached == enabling &&
                      observed.generation == generation);
                check(observed.diagnostic.find("not submitted") != std::string::npos);
            }
            check(preference_writes == 1 && sqlite3_cancel_auto_extension(hook) == 1);
            auto attach = request(Action::attach);
            check(attach.ok == (fault == PreferenceFault::rollback ? !enabling : enabling) &&
                  attach.attached == (enabling || attach.ok));
            auto enabled = request(Action::enable);
            check(enabled.ok && enabled.attached && enabled.enabled && enabled.generation == 3);
            bool joined = false;
            host->quiesce([&] { joined = true; });
            check(joined);
            host.reset();
            check(!uv_loop_close(&loop));
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
            check(!ec);
        }
}
void test_live_registry() {
    uv_loop_t loop;
    check(uv_loop_init(&loop) == 0);
    b::NativeToolHostOptions options;
    options.facet = std::make_unique<ReloadFacet>();
    auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
        b::NativeToolExecutionHost::create(&loop, std::move(options)));
    auto frozen = host->frozen_tools();
    auto identity = ir::tool_definitions(&frozen).data();
    check(identity && host->generation() == 1 && host->begin_turn("live"));
    std::vector<std::uint64_t> drained;
    auto retire = [&](std::uint64_t generation) { drained.push_back(generation); };
    auto changed = ReloadFacet::manifest(2, false);
    changed.provider_tools[0].description += "changed";
    check(host->publish_routes(1, std::move(changed), retire)->code ==
          b::ToolHostCode::surface_error);
    check(host->publish_routes(0, ReloadFacet::manifest(2, false), retire).has_value());
    check(host->publish_routes(1, ReloadFacet::manifest(1, false), retire).has_value());
    check(host->generation() == 1 && drained.empty());
    auto weather = [](std::string call) {
        return b::ToolCallRequest{
            "live",      std::move(call),
            "call_tool", {{"alias", "facet_weather"}, {"arguments", ir::Json::object()}},
            0,           {0, 1, 0},
            true};
    };
    auto invoke = [&](b::ToolCallRequest request) {
        std::optional<b::ToolCallOutcome> outcome;
        check(host->submit_call(std::move(request), [&](b::ToolCallOutcome result) {
            outcome.emplace(std::move(result));
        }) == n::Enqueue::queued);
        uv_run(&loop, UV_RUN_DEFAULT);
        check(outcome.has_value());
        return std::move(*outcome);
    };
    check(std::holds_alternative<b::ToolTransform>(invoke(weather("transform"))));
    std::optional<b::ToolCallResult> old;
    check(host->submit_call(weather("hold"), [&](b::ToolCallOutcome result) {
        old.emplace(take<b::ToolCallResult>(std::move(result)));
    }) == n::Enqueue::queued);
    check(!host->publish_routes(1, ReloadFacet::manifest(2, false), retire));
    check(host->generation() == 2 && drained.empty() && host->indirect_tool_count() == 0);
    auto current = host->frozen_tools();
    check(ir::tool_definitions(&current).data() == identity);
    auto absent = take<b::ToolCallResult>(invoke(weather("absent")));
    check(!absent.result.value.ok && old && old->result.value.content == "1");
    auto direct = take<b::ToolCallResult>(
        invoke({"live", "direct", "facet_math", ir::Json::object(), 0, {0, 1, 0}, true}));
    check(!direct.success_hint && direct.result.value.content == "2" && old->commit_delivery() &&
          old->acknowledge());
    old.reset();
    check(drained.empty());
    auto resume = weather("transform");
    resume.transform = b::ToolTransformResult{true, "answer"};
    auto stale = resume;
    stale.round_index++;
    check(take<n::Fault>(invoke(std::move(stale))).kind == n::FaultKind::stale);
    auto result = take<b::ToolCallResult>(invoke(resume));
    check(result.result.value.content == "1" && drained == std::vector<std::uint64_t>{1});
    check(take<n::Fault>(invoke(std::move(resume))).kind == n::FaultKind::stale);
    check(!host->publish_routes(2, ReloadFacet::manifest(3, true), retire));
    check(take<b::ToolCallResult>(invoke(weather("new"))).result.value.content == "3");
    auto restored = take<b::ToolCallResult>(
        invoke({"live", "restored", "facet_math", ir::Json::object(), 0, {0, 1, 0}, true}));
    check(restored.success_hint.has_value());
    check(std::holds_alternative<b::ToolTransform>(invoke(weather("transform"))));
    check(!host->publish_routes(3, ReloadFacet::manifest(4, false), retire));
    check(drained == std::vector<std::uint64_t>({1, 2}));
    host->end_turn("live");
    check(drained == std::vector<std::uint64_t>({1, 2, 3}));
    check(host->begin_turn("next"));
    auto delivery = take<b::ToolCallResult>(
        invoke({"next", "hold", "facet_math", ir::Json::object(), 0, {0, 1, 0}, true}));
    check(delivery.commit_delivery());
    auto acknowledge = delivery.acknowledge;
    delivery = {};
    check(!host->publish_routes(4, ReloadFacet::manifest(5, true), retire));
    check(drained.back() == 3 && acknowledge());
    acknowledge = {};
    check(drained.back() == 4);
    host->end_turn("next");
    bool joined = false;
    host->quiesce([&] { joined = true; });
    check(joined && host->publish_routes(5, ReloadFacet::manifest(6, true), retire).has_value());
    host.reset();
    check(uv_loop_close(&loop) == 0);
}

void test_transform_scope() {
    uv_loop_t loop;
    check(uv_loop_init(&loop) == 0);
    using Route = b::ToolFacetManifest::TransformRoute;
    auto create = [&](std::vector<Route> routes) {
        b::NativeToolHostOptions options;
        auto facet = std::make_unique<RankedFacet>(1);
        facet->transforms = std::move(routes);
        options.facet = std::move(facet);
        return b::NativeToolExecutionHost::create(&loop, std::move(options));
    };
    Route weather{"facet_weather", "plugin:weather.report", {512, 0.7}};
    for (auto invalid :
         std::vector<std::vector<Route>>{{weather, weather},
                                         {{"facet_weather", "plugin:math.multiply", {512, 0.7}}},
                                         {{"facet_math", "plugin:math.multiply", {512, 0.7}}},
                                         {{"facet_weather", "plugin:weather.report", {0, 0.7}}}}) {
        check(take<b::ToolHostError>(create(std::move(invalid))).code ==
              b::ToolHostCode::facet_error);
    }
    for (bool permit : {false, true}) {
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            create(permit ? std::vector<Route>{weather} : std::vector<Route>{}));
        std::optional<b::ToolCallOutcome> done;
        check(host->submit_call({"rank",
                                 "probe",
                                 "call_tool",
                                 {{"alias", "facet_weather"}, {"arguments", ir::Json::object()}},
                                 0,
                                 {0, 1, 0},
                                 true},
                                [&](b::ToolCallOutcome outcome) {
                                    done.emplace(std::move(outcome));
                                }) == n::Enqueue::queued);
        uv_run(&loop, UV_RUN_DEFAULT);
        check(done.has_value());
        if (permit) {
            auto transform = take<b::ToolTransform>(std::move(*done));
            check(transform.policy.output_tokens == 512 && transform.policy.temperature == 0.7);
        } else
            check(take<n::Fault>(std::move(*done)).kind == n::FaultKind::schema);
        bool joined = false;
        host->quiesce([&] { joined = true; });
        check(joined);
    }
    check(uv_loop_close(&loop) == 0);
}

void test_facet_search_rank() {
    for (unsigned mismatch = 0; mismatch < 4; ++mismatch) {
        uv_loop_t loop;
        check(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        auto facet = std::make_unique<RankedFacet>(1);
        if (mismatch == 0)
            facet->generation = facet->dispatch_generation = facet->catalog_generation =
                facet->rank_generation = 0;
        if (mismatch == 1)
            facet->dispatch_generation = 2;
        if (mismatch == 2)
            facet->catalog_generation = 2;
        if (mismatch == 3)
            facet->rank_generation = 2;
        options.facet = std::move(facet);
        auto error =
            take<b::ToolHostError>(b::NativeToolExecutionHost::create(&loop, std::move(options)));
        check(error.code == b::ToolHostCode::invalid_manifest &&
              error.diagnostic == "inconsistent tool facet generation");
        check(uv_loop_close(&loop) == 0);
    }
    {
        uv_loop_t loop;
        check(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        options.facet = std::make_unique<RankedFacet>(1);
        auto host = take<std::unique_ptr<b::NativeToolExecutionHost>>(
            b::NativeToolExecutionHost::create(&loop, std::move(options)));
        check(host->indirect_tool_count() == 1);
        auto invoke = [&](std::string name, ir::Json args, bool allowed = true) {
            std::optional<b::ToolCallOutcome> done;
            check(host->submit_call(
                      {"rank", "probe", std::move(name), std::move(args), 0, {0, 1, 0}, allowed},
                      [&](b::ToolCallOutcome result) { done.emplace(std::move(result)); }) ==
                  n::Enqueue::queued);
            uv_run(&loop, UV_RUN_DEFAULT);
            check(done.has_value());
            return std::move(*done);
        };
        auto revoked = take<n::Fault>(invoke("search_tools", ir::Json::object(), false));
        check(revoked.kind == n::FaultKind::revoked);
        auto reject = [&](std::string name, ir::Json args, std::string_view expected) {
            auto result = take<b::ToolCallResult>(invoke(std::move(name), std::move(args)));
            check(!result.result.value.ok && result.receipt &&
                  result.receipt->kind == b::InvocationKind::rejected);
            check(result.receipt->effect == ir::Effect::not_started &&
                  result.receipt->retry == ex::Retry::correct_input);
            auto body = take<ir::Json>(ir::parse_json(result.result.value.content));
            check(body["error"]["code"] == "invalid_arguments");
            check(body["error"]["message"].get<std::string>().find(expected) != std::string::npos);
            check(result.result.value.content.find("opaque-fixture-key") == std::string::npos);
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
        auto invalid_recall = [&](ir::Json args, std::string_view expected) {
            auto result = b::recall_tool::decode(std::move(args));
            check(take<ir::Error>(std::move(result)).diagnostic.starts_with(expected));
        };
        invalid_recall({{"queries", {"a", 4}}}, "queries must be an array of strings");
        invalid_recall({{"topic_scope", true}}, "topic_scope must be an array of strings");
        invalid_recall({{"view", "other"}}, "view must be origin or summary");
        invalid_recall({{"provider_id", " "}}, "provider_id must be a nonblank string or null");
        invalid_recall({{"opaque-fixture-key", true}}, "unexpected argument");
        auto recall = take<n::memory::recall::Input>(b::recall_tool::decode(
            {{"queries", {"a"}}, {"provider_id", nullptr}, {"mem_ref", nullptr}, {"limit", 10}}));
        check(recall.queries == std::vector<std::string>{"a"} && recall.limit == 10 &&
              recall.provider.empty() && recall.mem_ref.empty());
        auto scoped = [&](ir::Json query) {
            auto result = take<b::ToolCallResult>(invoke("search_tools", std::move(query)));
            check(result.result.value.ok);
            return take<ir::Json>(ir::parse_json(result.result.value.content));
        };
        auto directory = scoped({{"domain", " Math "}});
        check(directory["returned_count"] == 0 && directory["directory"]["total_count"] == 1 &&
              directory["directory"]["tools"][0]["alias"] == "facet_math");
        auto exact = scoped({{"domain", "math"}, {"query", "facet_math"}, {"facets", true}});
        check(exact["returned_count"] == 1 && exact["hits"][0]["alias"] == "facet_math" &&
              !exact["hits"][0].contains("score") &&
              exact["facets"]["modules"][0]["module_id"] == "python");
        auto excluded = scoped({{"domain", "math"}, {"query", "facet_weather"}});
        check(excluded["returned_count"] == 0 && excluded["directory"]["total_count"] == 1);
        auto empty = scoped({{"domain", "math"}, {"namespace", "inspect"}});
        check(empty["returned_count"] == 0 && !empty.contains("directory"));
        reject("search_tools", {{"module_name", "python"}, {"module_id", "python"}},
               "specify only one of module_name and module_id");
        auto filtered = take<b::ToolCallResult>(
            invoke("search_tools", {{"query", "multiply numbers"}, {"module_id", "absent"}}));
        check(filtered.result.value.ok &&
              take<ir::Json>(ir::parse_json(filtered.result.value.content))["returned_count"] == 0);
        reject("search_tools", {{"tags", {"math", 1}}}, "tags must contain only strings");
        reject("search_tools", {{"limit", std::numeric_limits<std::uint64_t>::max()}},
               "limit must be an integer from 1 to 5");
        reject("man_tool", {{"name", "facet_math"}, {"alias", "facet_weather"}},
               "specify only one of name and alias");
        reject("call_tool", {{"alias", "facet_weather"}, {"args", ir::Json::object()}},
               "use arguments with alias, not args");
        auto manual = take<b::ToolCallResult>(invoke("man_tool", {{"name", "search_tools"}}));
        check(manual.result.value.ok &&
              manual.result.value.content.find("introspection") != std::string::npos);
        for (auto ns : {"inspect", "introspection", "action", "operation"}) {
            auto result =
                take<b::ToolCallResult>(invoke("search_tools", {{"namespace", ns},
                                                                {"query", "multiply numbers"},
                                                                {"family", "example"},
                                                                {"module_name", "python"}}));
            auto parsed = take<ir::Json>(ir::parse_json(result.result.value.content));
            check(result.result.value.ok &&
                  parsed["returned_count"] == (std::string_view(ns).starts_with("i") ? 0 : 1));
        }
        unsigned index = 0;
        auto search = [&](char const* query, ir::Json& out) {
            check(host->submit_call({"rank",
                                     "rank-" + std::to_string(index),
                                     "search_tools",
                                     ir::Json{{"query", query}},
                                     index++,
                                     {0, 1, 0},
                                     true},
                                    [&](b::ToolCallOutcome result) {
                                        auto value = take<b::ToolCallResult>(std::move(result));
                                        // A native builtin result carries no delivery custody.
                                        check(!value.commit_delivery && !value.acknowledge);
                                        auto parsed = ir::parse_json(value.result.value.content);
                                        check(std::holds_alternative<ir::Json>(parsed));
                                        out = std::get<ir::Json>(std::move(parsed));
                                    }) == n::Enqueue::queued);
            uv_run(&loop, UV_RUN_DEFAULT);
            check(!out.is_null());
        };
        ir::Json hit, other, miss;
        // A two-word intent finds the tool although neither word is in its alias.
        search("multiply numbers", hit);
        check(hit["returned_count"] == 1 && hit["hits"][0]["alias"] == "facet_math" &&
              !hit["hits"][0].contains("score"));
        check(hit["total_count"] == 1 && hit["omitted_weaker_count"] == 0);
        search("weather forecast", other);
        check(other["returned_count"] == 1 && other["hits"][0]["alias"] == "facet_weather");
        search("zebra unrelated", miss);
        check(miss["returned_count"] == 0 && miss["hits"].empty());
        check(miss["usage_hint"].get<std::string>().starts_with("No tools matched."));
        bool joined = false;
        host->quiesce([&] { joined = true; });
        check(joined);
        host.reset();
        check(uv_loop_close(&loop) == 0);
    }
    {
        // Rank facts are all or nothing: a facet tool without a record refuses the host.
        uv_loop_t loop;
        check(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        options.facet = std::make_unique<RankedFacet>(2);
        auto created = b::NativeToolExecutionHost::create(&loop, std::move(options));
        auto* err = std::get_if<b::ToolHostError>(&created);
        check(err != nullptr && err->code == b::ToolHostCode::invalid_manifest &&
              err->diagnostic.find("facet_weather") != std::string::npos);
        check(uv_loop_close(&loop) == 0);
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
        check(reply && reply->transport_ok && !reply->ok && !reply->delivery_token &&
              reply->provider_id == "provider");
        check(reply->receipt && reply->receipt->valid(false));
        check(reply->receipt->kind == (started ? failed : rejected));
        check(reply->receipt->effect == (started ? Effect::unknown : Effect::not_started));
        check(reply->receipt->retry == (started    ? Retry::reconcile_first
                                        : argument ? Retry::correct_input
                                                   : Retry::do_not_retry));
        check(reply->status == (started || argument ? "error" : "rejected"));
        check(reply->content == reply->structured_json);
        auto guidance = nlohmann::json::parse(reply->model_metadata_json, nullptr, false);
        check(guidance.is_object() && !guidance["recovery"].empty());
        auto parsed = nlohmann::json::parse(reply->content, nullptr, false);
        check(parsed.is_object() && parsed["ok"] == false &&
              parsed["error"]["code"] == (name == "policy_denied" ? "approval_denied" : name));
        check(parsed["error"]["retry"] == (started    ? "reconcile_first"
                                           : argument ? "correct_input"
                                                      : "do_not_retry"));
        if (name == "handler_error")
            check(
                reply->content ==
                R"({"ok": false, "error": {"code": "handler_error", "message": "a\n\"\u6587", "retry": "reconcile_first"}})");
    }
    check(!b::invocation_failure("approval_approved", "provider", ""));
    check(!b::invocation_failure("approval_denied", "provider", "forged"));
    check(!b::invocation_failure("invalid_tool_outcome", "provider", "forged"));
}
} // namespace

void test_native_schedule_single_source() {
    for (auto key : {"is_parallel_safe", "lifecycle_access"}) {
        uv_loop_t loop;
        check(uv_loop_init(&loop) == 0);
        b::NativeToolHostOptions options;
        b::NativeToolSpec spec{b::ToolSchedule::exclusive};
        spec.definition.name = "test_tool";
        spec.definition.description = "Check scheduling";
        spec.definition.input_schema = {{"type", "object"}};
        spec.canonical = "native:test";
        spec.domain = "test";
        spec.handler = [](b::ToolCallRequest const&) -> b::ToolCallOutcome {
            return b::ToolCallResult{};
        };
        auto& facts = spec.discovery.emplace();
        facts.module = "test";
        facts.name_space = "operation";
        facts.rank.alias = facts.rank.lower_alias = spec.definition.name;
        facts.rank.domain = spec.domain;
        if (std::string_view(key) == "is_parallel_safe")
            facts.contract["execution"][key] = true;
        else
            facts.contract["execution"][key] = "shared";
        options.native_tools.push_back(std::move(spec));
        auto error =
            take<b::ToolHostError>(b::NativeToolExecutionHost::create(&loop, std::move(options)));
        check(error.code == b::ToolHostCode::invalid_manifest &&
              error.diagnostic.find("ToolSchedule") != std::string::npos);
        check(uv_loop_close(&loop) == 0);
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
        check(combined.kind == n::FaultKind::schema && combined.diagnostic.find("first") == 0 &&
              combined.diagnostic.find("second") != std::string::npos);
        check(combined.extent == (extent == not_applied ? not_applied : uncertain));
        check(merge(std::move(combined), failure()).extent ==
              (extent == not_applied ? not_applied : uncertain));
    }
    b::ToolCallResult slot;
    check(merge(failure(), slot).extent == uncertain);
    slot.receipt = b::InvocationReceipt{b::InvocationKind::complete, ir::Effect::none};
    check(merge(failure(), slot).extent == not_applied);
    slot.result.value.effect = ir::Effect::applied;
    check(merge(failure(), slot).extent == uncertain);
    slot.result.value.effect = ir::Effect::none;
    slot.receipt->effect = ir::Effect::unknown;
    check(merge(failure(), slot).extent == uncertain);
}

int main(int argc, char** argv) {
    test_native_schedule_single_source();
    test_group_abort();
    check(argc >= 2);
    static_assert(!std::is_default_constructible_v<b::NativeToolSpec>);
    ir::Json declaration = {{"lifecycle_access", "shared"}};
    check(!b::scheduling_valid(&declaration));
    declaration["is_parallel_safe"] = 1;
    check(!b::scheduling_valid(&declaration));
    declaration["is_parallel_safe"] = true;
    check(b::scheduling_valid(&declaration));
    declaration["lifecycle_access"] = "exclusive";
    check(!b::scheduling_valid(&declaration));
    declaration["is_parallel_safe"] = false;
    check(b::scheduling_valid(&declaration));
    declaration["search_contract"]["execution"]["is_parallel_safe"] = true;
    check(!b::scheduling_valid(&declaration));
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
