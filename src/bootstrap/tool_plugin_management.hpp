#pragma once
#include "native_tool_execution.hpp"
#include "plugin_override.hpp"
#include "../persistence/io.hpp"
#include <openssl/rand.h>
#include <uv.h>
#include <sys/wait.h>
#include "../config/plugin_service.hpp"
#include "../config/plugin_management.hpp"
#include "../config/plugin_batch.hpp"
#include "../config/plugin_data.hpp"
#include "../config/plugin_preferences.hpp"
#include "../config/plugin_retirement.hpp"
#include <lease/lease.hpp>
#define SM_DEF "control_text_join.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap {
namespace pd = config::plugin_data;
namespace pb = config::plugin_batch;
namespace graph = config::plugin_dependency;
namespace pm = config::plugin_management;
namespace pa = config::plugin_attach;
namespace pr = config::plugin_retirement;

// A single host owns the changing route table. The callback port is stable
// across publication, even though the dispatch implementation is replaced.
// Only independent installed providers have an empty dependency closure.
struct NativeToolExecutionHost::Management {
    using Finish = std::function<void(ToolPluginReceipt)>;
    using Status = pa::Status;
    using Code = pa::Code;
    struct Registration {
        bool attached = true, enabled = true;
        std::string cleanup_error{};
        bool default_enabled = true;
        std::vector<std::string> dependencies{};
        std::set<std::string> suspended_by{};
        std::string channel_version{};
        std::uint64_t channel_revision = 1;
        pm::Source source = pm::Source::first_party;
        // Registry revisions can change while the plugin remains attached.
        std::uint64_t mount_generation{};
        std::optional<DiscoveredService> discovered{};
        std::string community_version{};
    };
    struct Transaction {
        std::string id, target;
        Finish finish;
        pb::Owner batch;
        std::optional<pb::Step> detaching{};
        struct Frame {
            std::string id;
            pa::Step step;
        };
        std::vector<Frame> path{};
        std::uint64_t correlation{};
        bool changed = false, unloaded = false, enabling = false;
        bool write_unknown = false, reconciliation_only = false, refresh = false;
        std::string error{};
        pm::Owner management;
        pr::Owner retirement;
        pa::Owner attachment;
        std::optional<pm::Step> parent{};
        std::optional<pr::Step> retiring{};

        std::optional<ToolFacetManifest> staged{};
        std::optional<std::unique_ptr<TaskEventSource>> events{};
        std::uint64_t candidate{};
        std::optional<std::uint64_t> switch_ticket{};
        bool idle_confirmed = false;
    };
    struct Join final : jacquard::ControlTextJoinPhase::Machine<Join> {
        struct Rules {
            template <State F, Event E, State T>
            constexpr bool operator()(trans_t<F, E, T>, Join&) const noexcept {
                return true;
            }
        };
        using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    };
    struct TextLoan {
        persistence::Descriptor reader, writer;
        PluginControlReply reply{};
        std::optional<ControlTextFault> failure{};
        Join phase{};
    };
    // Observe only our direct children, without stealing libuv's waitpid receipt.
    // The PID is never used to signal a process or authorize an RPC.
    struct Watch {
        int pid{};
        std::vector<std::string> blocked{};
        config::plugin_service::Lifetime lifetime;
    };
    struct Clock : uv_timer_t {
        std::function<void()> tick, closed;
        static void fire(uv_timer_t* timer) noexcept {
            auto invoke = static_cast<Clock*>(timer)->tick;
            invoke();
        }
        struct Close {
            void operator()(Clock* timer) const noexcept {
                timer->tick = {};
                uv_close(reinterpret_cast<uv_handle_t*>(static_cast<uv_timer_t*>(timer)),
                         [](uv_handle_t* raw) {
                             auto* timer = static_cast<Clock*>(reinterpret_cast<uv_timer_t*>(raw));
                             auto done = std::move(timer->closed);
                             delete timer;
                             if (done)
                                 done();
                         });
            }
        };
    };
    struct State {
        lease::access::exclusive_access<NativeToolExecutionHost> host;
        std::map<std::string, Registration> entries;
        std::uint64_t issued;
        std::optional<Transaction> current;
        std::string replacement_job{}, replacement_id{};
        TaskEventPort task_events{};
        ChannelPluginPort channels{};
        std::string database{};
        std::map<std::string, Transaction> unconfirmed{};
        std::vector<std::string> order{};
        struct Grant {
            std::uint64_t mount, binding, review_slot = 0;
        };
        std::map<std::string, Grant> controls{};
        PublishPluginCommands publish_controls{};
        ResolvePluginAction resolve_action{};
        PluginControlDone control_done{}, preview_terminal{};
        std::map<std::string, ControlTextCapture> control_captures{};
        std::vector<model::replay::CatalogBinding> captured{};
        std::map<std::string, ControlTextOpen> control_text{};
        std::optional<TextLoan> loan{};
        std::map<std::string, ControlReviewBinding> control_reviews{};
        bool review_pending = false, timer_control = false;
        std::optional<ControlReviewReply> review_reply{};
        std::unique_ptr<Clock, Clock::Close> clock{};
        std::map<std::string, Watch> watches{};
        ProviderOverride extension{};
        // A failed retirement transaction is not consent to switch to
        // the basic provider. Require successful explicit reconciliation.
        std::optional<std::uint64_t> failed_withdrawal{};
        std::unordered_map<std::string, int> managers{};
        std::unordered_map<std::string, std::vector<std::string>> probes{};
    };
    std::unique_ptr<State> state;
    lease::access::shared_access<Management const> continuation =
        lease::access::make_ro(std::as_const(*this));
    explicit Management(lease::access::exclusive_access<NativeToolExecutionHost> host,
                        std::uint64_t generation)
        : state(new(std::nothrow) State{std::move(host), {}, generation, {}}) {}

    void fence_manager(Watch& watch, std::string id) const;
    bool fenced(std::string_view alias) const {
        if (!state->current)
            return false;
        if (state->extension.owns(state->current->id) && state->extension.covers(alias))
            return true;
        if (!state->current->retiring)
            return false;
        auto it = state->probes.find(state->current->target);
        return it != state->probes.end() &&
               std::ranges::find(it->second, alias) != it->second.end();
    }
    void probe_idle() const {
        auto& tx = *state->current;
        auto generation = state->host->generation();
        auto const& entry = state->entries.find(tx.target)->second;
        auto prefix = entry.community_version.empty() ? "pal.plugins_builtin." : "pal.community.";
        auto result = state->host->submit_binding(
            ToolBindingProbe{generation, prefix + tx.target + ".native_tools"},
            [port = continuation, generation](ToolBindingOutcome result) {
                auto proof = std::get_if<ToolBindingIdle>(&result);
                if (!proof || proof->generation != generation ||
                    generation != port->state->host->generation())
                    return port->idle_refused(
                        "Plugin idle check unavailable. Inspect the current attachment before retrying.");
                if (!proof->idle)
                    return port->idle_refused(
                        "Plugin busy. Finish the active sessions and settle outstanding deliveries before switching.");
                port->state->current->idle_confirmed = true;
                port->retired(pa::CallbackReceipt{Status::ok, {}});
            });
        if (result != Enqueue::queued)
            idle_refused(
                result == Enqueue::full
                    ? "Execution busy. Wait for outstanding calls and deliveries to finish."
                    : "Plugin idle proof could not be requested.");
    }
    void idle_refused(std::string reason) const {
        state->current->error = reason;
        retired(pa::CallbackReceipt{Status::error, std::move(reason)});
    }
    bool lost_override(std::string_view alias) const {
        return state->failed_withdrawal && state->extension.covers(alias);
    }
    bool unavailable(std::string_view alias) const {
        for (auto const& [id, watch] : state->watches)
            if (!watch.blocked.empty() &&
                std::ranges::find(watch.blocked, alias) != watch.blocked.end())
                return true;
        return false;
    }
    bool supervise(uv_loop_t* loop) const {
        auto timer = std::unique_ptr<Clock>(new (std::nothrow) Clock{});
        if (!timer || uv_timer_init(loop, timer.get()))
            return false;
        std::unique_ptr<Clock, Clock::Close> pending(timer.release());
        pending->tick = [port = continuation] { port->observe_children(); };
        uv_unref(reinterpret_cast<uv_handle_t*>(static_cast<uv_timer_t*>(pending.get())));
        if (uv_timer_start(pending.get(), Clock::fire, 250, 250))
            return false;
        state->clock = std::move(pending);
        return true;
    }
    void recovered(std::string id, ToolPluginReceipt receipt) const {
        namespace service = config::plugin_service;
        if (!state->clock)
            return;
        auto tracked = state->watches.find(id);
        if (tracked == state->watches.end()) {
            std::fputs("lost Manager watch ticket\n", stderr);
            return;
        }
        auto& watch = tracked->second;
        auto& life = watch.lifetime;
        auto now = uv_now(state->clock->loop);
        auto const& managers = state->managers;
        auto found = managers.find(id);
        if (receipt.ok && receipt.attached && found != managers.end()) {
            watch.pid = found->second;
            if (life.authenticated(life.generation(), now).action != service::Action::available)
                std::fprintf(stderr, "plugin %s recovery confirmation refused\n", id.c_str());
            else {
                watch.blocked.clear();
                std::fprintf(stderr, "plugin %s Manager attachment restored\n", id.c_str());
            }
            return;
        }
        auto next = life.exited(life.generation(), now);
        std::fprintf(stderr, "plugin %s Manager recovery failed, retry delay %llu ms\n", id.c_str(),
                     static_cast<unsigned long long>(next.delay_ms));
    }
    void observe_children() const {
        namespace service = config::plugin_service;
        if (state->current || state->review_pending || state->control_done ||
            !state->replacement_job.empty())
            return;
        auto const& managers = state->managers;
        auto now = uv_now(state->clock->loop);
        for (auto const& [id, pid] : managers) {
            auto it = state->watches.find(id);
            if (it != state->watches.end() && it->second.pid == pid)
                continue;
            state->watches.erase(id);
            auto& watch = state->watches.try_emplace(id).first->second;
            watch.pid = pid;
            auto started = watch.lifetime.launch();
            if (watch.lifetime.authenticated(started.generation, now).action !=
                service::Action::available)
                std::fprintf(stderr, "plugin %s Manager watch failed\n", id.c_str());
        }
        for (auto& [id, watch] : state->watches) {
            auto binding = state->entries.find(id);
            if (binding == state->entries.end())
                continue;
            auto const& entry = binding->second;
            if (!entry.enabled || !entry.suspended_by.empty() || !entry.cleanup_error.empty() ||
                state->unconfirmed.contains(id))
                continue;
            auto& life = watch.lifetime;
            if (life.state() == service::S::Ready) {
                if (!entry.attached || !managers.contains(id))
                    continue;
                siginfo_t info{};
                auto rc = ::waitid(P_PID, static_cast<id_t>(watch.pid), &info,
                                   WEXITED | WNOHANG | WNOWAIT);
                if (rc < 0 && errno != ECHILD) {
                    if (errno != EINTR)
                        std::fprintf(stderr, "plugin %s Manager observation failed (%d)\n",
                                     id.c_str(), errno);
                    continue;
                }
                if (rc == 0 && !info.si_pid)
                    continue;
                fence_manager(watch, id);
                auto next = life.exited(life.generation(), now);
                std::fprintf(stderr, "plugin %s Manager exited, retry delay %llu ms\n", id.c_str(),
                             static_cast<unsigned long long>(next.delay_ms));
            }
            if (life.state() != service::S::Waiting)
                continue;
            auto step = life.retry(life.generation(), now);
            if (step.code == service::Code::early)
                continue;
            if (step.action != service::Action::spawn || !state->host->reserve_continuation()) {
                std::fprintf(stderr, "plugin %s Manager recovery admission refused\n", id.c_str());
                return;
            }
            auto done = [port = continuation, id](ToolPluginReceipt receipt) {
                port->recovered(id, std::move(receipt));
                port->state->host->release_continuation();
            };
            if (begin(id, entry.attached ? ToolPluginAction::reload : ToolPluginAction::attach,
                      done, {}, true) != Enqueue::queued)
                done({false, false, false, false, 0, "manager recovery not submitted"});
            return;
        }
    }
    struct ControlWork {
        std::uint64_t generation;
        std::string wire;
    };
    std::uint64_t review_slot(PluginCommands const& group) const {
        auto registration = state->control_reviews.find(group.owner);
        if (registration != state->control_reviews.end())
            for (auto const& action : group.actions)
                if (action.kind == registration->second.kind && !action.require_confirmation &&
                    action.access == execution::GateMode::shared)
                    return action.slot;
        return 0;
    }
    // Service wake is a capability of the mounted review action. It never
    // builds a human command or inherits a channel identity.
    void review_deadline(std::uint64_t generation, int delay, std::function<void(int)> done) const {
        auto found = std::ranges::find_if(
            state->controls, [](auto const& entry) { return entry.second.review_slot != 0; });
        if (found == state->controls.end() || delay < 0)
            return done(delay);
        auto retry = delay > 0 ? std::min(delay, 250) : 250;
        if (!state->replacement_job.empty() || state->review_pending || state->current ||
            state->control_done)
            return done(retry);
        auto owner = found->first;
        auto grant = found->second;
        ir::Json request{{"owner", owner},
                         {"binding", grant.binding},
                         {"slot", grant.review_slot},
                         {"operation", "review_due"}};
        auto wire = request.dump();
        auto code = state->host->submit_lane<ControlWork, std::string>(
            {generation, std::move(wire)},
            [port = continuation, generation, delay, retry, done, request = std::move(request),
             owner](std::string text) mutable {
                auto& slot = *port->state;
                if (slot.host->generation() != generation)
                    return done(0);
                auto value = ir::Json::parse(text, nullptr, false);
                if (!value.is_object())
                    return done(-1);
                if (value.contains("delay") && value["delay"].is_number_unsigned()) {
                    auto wake = value["delay"].get<std::uint64_t>();
                    if (wake > std::numeric_limits<int>::max())
                        return done(-1);
                    return done(!wake    ? delay
                                : !delay ? static_cast<int>(wake)
                                         : std::min(delay, static_cast<int>(wake)));
                }
                if (!slot.replacement_job.empty() || slot.review_pending || slot.current ||
                    slot.control_done)
                    return done(retry);
                auto registered = slot.control_reviews.find(owner);
                if (registered == slot.control_reviews.end() || !value.contains("kind") ||
                    value["kind"] != registered->second.kind || !value.contains("scope") ||
                    value["scope"] != owner || !value.contains("review_request") ||
                    value["review_request"] != true || !value.contains("confirm") ||
                    value["confirm"] != false || !value.contains("text_endpoints") ||
                    value.contains("text_run"))
                    return done(-1);
                request["operation"] = "execute";
                request["action"] = std::move(value);
                slot.timer_control = true;
                slot.control_done = [port, done = std::move(done),
                                     retry](PluginControlReply result) {
                    port->state->timer_control = false;
                    done(result.ok ? retry : -1);
                };
                port->resolve_endpoints(std::move(request));
            });
        if (code != Enqueue::queued)
            done(code == Enqueue::full ? retry : -1);
    }
    void deliver_control(PluginControlReply reply) const {
        state->captured.clear();
        state->preview_terminal = {};
        auto done = std::exchange(state->control_done, {});
        done(std::move(reply));
    }
    // The FF action and the libuv watcher may complete in either order.
    // Retain the command grant until both physical participants have joined.
    template <Join::Event E> void join_control() const {
        static_assert(Join::validate_rulebook());
        auto& loan = *state->loan;
        if (!loan.phase.dispatch<E>())
            loan.failure = ControlTextFault{"Unexpected text join receipt."};
        if (loan.phase.state() != Join::State::Joined)
            return;
        auto reply = std::move(loan.reply);
        if (loan.failure) {
            reply.ok = false;
            reply.text += "\n" + std::move(loan.failure->diagnostic);
        }
        state->loan.reset();
        deliver_control(std::move(reply));
        state->host->release_continuation();
    }
    void control_finish(PluginControlReply reply) const {
        if (!state->loan)
            return deliver_control(std::move(reply));
        auto& loan = *state->loan;
        int writer = loan.writer.close(), reader = loan.reader.close();
        if (reader || writer) {
            reply.ok = false;
            reply.text += "\nText socket cleanup failed (" + std::to_string(reader) + "," +
                          std::to_string(writer) + ").";
        }
        loan.reply = std::move(reply);
        join_control<Join::Event::Action>();
    }
    void parsed_control(PluginCommandCall call, std::string wire, bool confirmed = false) const {
        auto action = ir::Json::parse(wire, nullptr, false);
        if (!action.is_object() || !action.contains("kind") || !action["kind"].is_string() ||
            !action.contains("scope") || !action["scope"].is_string() || !action.contains("args") ||
            !action["args"].is_object() || !action.contains("confirm") ||
            !action["confirm"].is_boolean())
            return control_finish({false, "Plugin command parsing failed."});
        auto result = state->resolve_action(
            {call, action["scope"].get<std::string>(), action["kind"].get<std::string>()});
        auto* grant = std::get_if<PluginActionDeclaration>(&result);
        if (!grant)
            return control_finish({false, "Plugin action admission refused."});
        if (!confirmed && (grant->require_confirmation || action["confirm"].get<bool>())) {
            auto prompt = "Confirm /" + call.name + " (" + call.owner + ", " + grant->kind + ")?";
            return control_finish(
                {true, std::move(prompt), PluginPreparedAction{std::move(call), std::move(wire)}});
        }
        ir::Json request{{"operation", "execute"},
                         {"owner", call.owner},
                         {"binding", call.binding_generation},
                         {"slot", grant->slot},
                         {"action", std::move(action)}};
        resolve_endpoints(std::move(request));
    }
    void resolve_endpoints(ir::Json request) const {
        auto& payload = request["action"];
        if (!payload.contains("text_endpoints"))
            return execute_control(std::move(request));
        auto queries = std::move(payload["text_endpoints"]);
        payload.erase("text_endpoints");
        if (!queries.is_array() || queries.empty() || queries.size() > 2 ||
            !state->control_captures.contains(request["owner"].get<std::string>()))
            return control_finish({false, "Plugin endpoint capture refused."});
        std::vector<std::optional<std::string>> names;
        for (auto const& query : queries) {
            if (query.is_null())
                names.emplace_back();
            else if (query.is_string() && !query.get_ref<std::string const&>().empty() &&
                     query.get_ref<std::string const&>().find('\0') == std::string::npos)
                names.emplace_back(query.get<std::string>());
            else
                return control_finish({false, "Invalid plugin endpoint query."});
        }
        request["captures"] = ir::Json::array();
        capture_control(std::move(request), std::move(names));
    }

    // The command retains its exclusive route across the asynchronous gap
    // between parse and execute. Each observation also holds a shutdown ticket.
    void capture_control(ir::Json request, std::vector<std::optional<std::string>> names) const {
        if (names.empty())
            return execute_control(std::move(request));
        auto capture = state->control_captures.find(request["owner"].get<std::string>());
        if (capture == state->control_captures.end() || !state->host->reserve_continuation())
            return control_finish({false, "Plugin endpoint capture closed."});
        auto name = std::move(names.front());
        names.erase(names.begin());
        auto expected = name;
        auto code = capture->second(
            std::move(name),
            [port = continuation, request = std::move(request), names = std::move(names),
             expected = std::move(expected)](ControlTextResult result) mutable {
                port->captured_control(std::move(request), std::move(names), std::move(expected),
                                       std::move(result));
                port->state->host->release_continuation();
            });
        if (code != Enqueue::queued) {
            control_finish({false, "Plugin endpoint capture not submitted (" +
                                       std::to_string(static_cast<int>(code)) + ")."});
            state->host->release_continuation();
        }
    }
    void captured_control(ir::Json request, std::vector<std::optional<std::string>> names,
                          std::optional<std::string> expected, ControlTextResult result) const {
        if (auto* fault = std::get_if<ControlTextFault>(&result))
            return control_finish({false, std::move(fault->diagnostic)});
        if (std::holds_alternative<ControlTextMissing>(result) &&
            (request["action"].contains("text_run") ||
             request["action"].contains("review_request")))
            return control_finish(
                {false, "Requested model endpoint unavailable. No generation was submitted."});
        if (auto* value = std::get_if<ControlTextEndpoint>(&result)) {
            auto binding = std::move(value->binding);
            if ((expected && *expected != binding.endpoint) ||
                (!state->captured.empty() &&
                 (binding.owner != state->captured.front().owner ||
                  binding.generation != state->captured.front().generation)))
                return control_finish({false, "Model catalogue changed during endpoint capture."});
            request["captures"].push_back(
                ir::Json::array({binding.endpoint, std::move(value->metadata)}));
            state->captured.push_back(std::move(binding));
        }
        capture_control(std::move(request), std::move(names));
    }
    void end_review(ir::Json request, std::optional<ControlTextFault> failure) const {
        if (!failure) {
            state->review_pending = false;
            if (state->host->deadline_changed_)
                state->host->deadline_changed_(true);
            return state->host->release_continuation();
        }
        request["review_failure"] = std::move(failure->diagnostic);
        auto queued = state->host->submit_lane<ControlWork, std::string>(
            {state->host->generation(), request.dump()}, [port = continuation](std::string wire) {
                if (wire.empty())
                    std::fputs("Review failure recording unconfirmed.\n", stderr);
                port->state->review_pending = false;
                if (port->state->host->deadline_changed_)
                    port->state->host->deadline_changed_(true);
                port->state->host->release_continuation();
            });
        if (queued != Enqueue::queued) {
            std::fputs("Review failure recording unavailable.\n", stderr);
            state->review_pending = false;
            state->host->release_continuation();
        }
    }
    void schedule_review(ir::Json request, ir::Json reservation) const {
        auto schedule = state->control_reviews.find(request["owner"].get<std::string>());
        if (schedule == state->control_reviews.end() || state->review_pending ||
            !reservation.is_object())
            return control_finish({false, "Review reservation refused."});
        for (auto key : {"run", "source", "stamp"})
            if (!reservation.contains(key) || !reservation[key].is_string() ||
                reservation[key].get_ref<std::string const&>().empty())
                return control_finish({false, "Invalid review reservation."});
        if (!state->host->reserve_continuation())
            return control_finish({false, "Review host closing."});
        state->review_pending = true;
        request["reservation"] = reservation;
        auto run = reservation["run"].get<std::string>();
        auto settle = [port = continuation,
                       request](std::optional<ControlTextFault> failure) mutable {
            port->end_review(std::move(request), std::move(failure));
        };
        auto code = schedule->second.schedule(
            run, reservation["source"].get<std::string>(),
            [port = continuation, request = std::move(request),
             bindings = std::move(state->captured)](std::string profile,
                                                    ControlReviewReturn send) mutable {
                auto& slot = *port->state;
                if (slot.control_done || slot.loan || !slot.review_pending)
                    return Enqueue::full;
                slot.captured = std::move(bindings);
                request["action"]["text_run"] = true;
                request["review_profile"] = std::move(profile);
                slot.control_done = [port,
                                     send = std::move(send)](PluginControlReply result) mutable {
                    auto value = std::exchange(port->state->review_reply, {});
                    if (!result.ok || !value)
                        return send(ControlTextFault{result.text.empty()
                                                         ? "Review receipt unavailable"
                                                         : std::move(result.text)});
                    send(std::move(*value));
                };
                port->execute_control(std::move(request));
                return Enqueue::queued;
            },
            settle);
        if (code != Enqueue::queued) {
            settle(ControlTextFault{"Review maintenance was not scheduled."});
            return control_finish({false, "Review maintenance was not scheduled."});
        }
        control_finish({true, ir::Json{{"status", "started"}, {"run_id", run}}.dump()});
    }
    void execute_control(ir::Json request) const {
        const bool reserve =
            request["action"].contains("review_request") && !request.contains("reservation");
        if (reserve && (state->review_pending || state->captured.empty() ||
                        !state->control_reviews.contains(request["owner"].get<std::string>()) ||
                        request["action"].contains("text_run")))
            return control_finish({false, "Review scheduling unavailable."});
        if (request["action"].contains("text_run")) {
            auto open = state->control_text.find(request["owner"].get<std::string>());
            if (request["action"]["text_run"] != true || open == state->control_text.end() ||
                state->captured.empty() || state->loan)
                return control_finish({false, "Plugin text access refused."});
            std::array<unsigned char, 16> bytes{};
            if (RAND_bytes(bytes.data(), bytes.size()) != 1)
                return control_finish({false, "Text session identity unavailable."});
            std::string token;
            constexpr char hex[] = "0123456789abcdef";
            for (auto byte : bytes) {
                token += hex[byte >> 4];
                token += hex[byte & 15];
            }
            uv_os_sock_t pair[2];
            if (int code = uv_socketpair(SOCK_STREAM, 0, pair, UV_NONBLOCK_PIPE, UV_NONBLOCK_PIPE))
                return control_finish(
                    {false, "Text socket unavailable (" + std::to_string(code) + ")."});
            TextLoan loan{persistence::Descriptor(pair[0]), persistence::Descriptor(pair[1])};
            if (!state->host->reserve_continuation())
                return control_finish({false, "Text session closed."});
            request["text_loan"] = ir::Json::array({token, loan.reader.get(), loan.writer.get()});
            state->loan.emplace(std::move(loan));
            auto code =
                open->second({state->loan->reader.get(), std::move(token),
                              std::move(state->captured), request.contains("review_profile")},
                             [port = continuation](std::optional<ControlTextFault> failure) {
                                 port->state->loan->failure = std::move(failure);
                                 port->join_control<Join::Event::Watcher>();
                             });
            if (code) {
                state->loan.reset();
                control_finish(
                    {false, "Text session was not submitted (" + std::to_string(code) + ")."});
                state->host->release_continuation();
                return;
            }
        }
        auto input = request.dump();
        auto admitted = state->host->submit_lane<ControlWork, std::string>(
            {state->host->generation(), std::move(input)},
            [port = continuation, reserve,
             allow_wake = state->control_reviews.contains(request["owner"].get<std::string>()),
             review = request.contains("review_profile"),
             request = reserve ? std::move(request) : ir::Json{}](std::string wire) mutable {
                auto response = ir::Json::parse(wire, nullptr, false);
                if (response.is_object() && response.contains("text_failure")) {
                    auto& failure = response["text_failure"];
                    if (!failure.is_object() || !failure.contains("submission") ||
                        !failure.contains("kind") || !failure.contains("diagnostic") ||
                        !failure["submission"].is_string() || !failure["kind"].is_string() ||
                        !failure["diagnostic"].is_string())
                        return port->control_finish(
                            {false, "Invalid plugin text failure receipt."});
                    auto text = "Plugin text invocation failed (" +
                                failure["submission"].get<std::string>() + ", " +
                                failure["kind"].get<std::string>() +
                                "): " + failure["diagnostic"].get<std::string>();
                    if (text.find('\0') != std::string::npos)
                        return port->control_finish(
                            {false, "Invalid plugin text failure diagnostic."});
                    return port->control_finish({false, std::move(text)});
                }
                if (allow_wake && response.is_object() && response.contains("deadline_changed") &&
                    response["deadline_changed"] == true && port->state->host->deadline_changed_)
                    port->state->host->deadline_changed_(true);
                if (reserve && response.is_object() && response.contains("reservation"))
                    return port->schedule_review(std::move(request),
                                                 std::move(response["reservation"]));
                if (review && response.is_object() && response.contains("evidence")) {
                    auto& evidence = response["evidence"];
                    if (evidence.is_null())
                        port->state->review_reply = ControlReviewUnchanged{};
                    else {
                        if (!evidence.is_object() || !evidence.contains("cursor") ||
                            !evidence["cursor"].is_number_unsigned())
                            return port->control_finish({false, "Invalid review evidence."});
                        for (auto key : {"candidate", "report", "before", "after"})
                            if (!evidence.contains(key) || !evidence[key].is_string())
                                return port->control_finish({false, "Malformed review evidence."});
                        port->state->review_reply =
                            ControlReviewEvidence{evidence["candidate"].get<std::string>(),
                                                  evidence["report"].get<std::string>(),
                                                  evidence["before"].get<std::string>(),
                                                  evidence["after"].get<std::string>(),
                                                  evidence["cursor"].get<std::uint64_t>()};
                    }
                    return port->control_finish({true, {}});
                }
                if (!response.is_object() || !response.contains("replies") ||
                    !response["replies"].is_array())
                    return port->control_finish({false, "Plugin action failed."});
                std::string text;
                for (auto const& row : response["replies"]) {
                    if (!row.is_string() ||
                        row.get_ref<std::string const&>().find('\0') != std::string::npos)
                        return port->control_finish({false, "Invalid plugin reply."});
                    if (!text.empty())
                        text += '\n';
                    text += row.get_ref<std::string const&>();
                }
                port->control_finish({true, std::move(text)});
            });
        if (admitted != Enqueue::queued)
            return control_finish({false, "Plugin action was not submitted."});
        // The background preview retains the grant and text loan until both
        // participants join. Publish its start only after actual FF admission.
        if (state->preview_terminal) {
            auto started = std::move(state->control_done);
            state->control_done = [port = continuation,
                                   done = std::exchange(state->preview_terminal, {})](
                                      PluginControlReply result) mutable {
                port->state->timer_control = false;
                done(std::move(result));
            };
            state->timer_control = true;
            started({true, {}});
        }
    }
    std::vector<graph::Node> nodes() const {
        std::vector<graph::Node> values;
        for (auto const& [id, e] : state->entries)
            if (e.channel_version.empty())
                values.push_back({id, e.dependencies, {}, e.attached || !e.cleanup_error.empty()});
        return values;
    }
    bool configure_dependencies() const {
        auto order = graph::plan({nodes(), graph::Topological{}});
        if (order.code != graph::Code::ok || !order.missing.empty())
            return false;
        state->order = std::move(order.values);
        for (auto const& id : state->order) {
            auto& entry = state->entries.find(id)->second;
            if (!entry.enabled)
                continue;
            for (auto const& dependency : entry.dependencies)
                if (!state->entries.find(dependency)->second.attached)
                    entry.suspended_by.insert(dependency);
            entry.attached = entry.attached && entry.suspended_by.empty();
            if (entry.attached)
                entry.mount_generation = state->host->generation();
        }
        return true;
    }
    bool available(std::string id) const {
        auto it = state->entries.find(id);
        return it != state->entries.end() && it->second.cleanup_error.empty() &&
               !state->unconfirmed.contains(id);
    }
    void finish(bool ok) const {
        auto tx = std::move(*state->current);
        state->current.reset();
        auto const& entry = state->entries.find(tx.id)->second;
        if (state->extension.owns(tx.id)) {
            if (ok && !tx.reconciliation_only)
                state->failed_withdrawal.reset();
            else if (tx.unloaded && !entry.attached)
                state->failed_withdrawal = state->host->generation();
        }
        tx.finish(
            {ok, tx.changed, tx.unloaded, entry.attached,
             entry.channel_version.empty() ? state->host->generation() : entry.channel_revision,
             std::move(tx.error), entry.enabled, tx.write_unknown, tx.reconciliation_only});
    }
    void failure(std::string error) const {
        state->current->error = std::move(error);
        finish(false);
    }
    void child_done(Status status) const {
        auto& tx = *state->current;
        if (!tx.parent)
            return finish(status == Status::ok);
        auto step = std::move(*tx.parent);
        manage(
            tx.management.settle({step.ticket, step.sequence, step.action, std::move(step.target),
                                  pa::CallbackReceipt{status, tx.error}}));
    }
    struct PreferenceReply {
        pd::Status status{};
        std::optional<bool> observed{};
        int read_error = 0;
    };
    struct Preference {
        std::string database, id;
        std::optional<bool> desired;
        bool default_enabled;
        std::string bundle_version;
        pd::Owner::BundleKind kind;
        PreferenceReply apply() const;
    };
    void preference_result(PreferenceReply reply) const {
        auto& tx = *state->current;
        auto& entry = state->entries.find(tx.id)->second;
        auto status = reply.status;
        if (tx.reconciliation_only || status.extent == pd::Extent::unknown ||
            (status.ok() && status.extent != pd::Extent::committed)) {
            if (!tx.reconciliation_only)
                tx.error = "Plugin preference commit unconfirmed (SQLite " +
                           std::to_string(status.system) + ", cleanup " +
                           std::to_string(status.cleanup) + ").";
            if (!reply.observed) {
                auto done = std::move(tx.finish);
                auto diagnostic = tx.error + " Preference read failed (SQLite " +
                                  std::to_string(reply.read_error) +
                                  "). The next request will only recheck storage.";
                ToolPluginReceipt receipt{false,
                                          tx.changed,
                                          tx.unloaded,
                                          entry.attached,
                                          entry.channel_version.empty() ? state->host->generation()
                                                                        : entry.channel_revision,
                                          std::move(diagnostic),
                                          entry.enabled,
                                          true,
                                          tx.reconciliation_only};
                auto id = tx.id;
                state->unconfirmed.emplace(std::move(id), std::move(tx));
                state->current.reset();
                return done(std::move(receipt));
            }
            auto step = std::move(*tx.parent);
            auto settled =
                tx.management.settle({step.ticket, step.sequence, step.action,
                                      std::move(step.target), pm::WriteObserved{*reply.observed}});
            if (settled.code != Code::ok || settled.detail.result != pm::Result::write_unconfirmed)
                return failure("Plugin preference observation rejected");
            entry.enabled = *reply.observed;
            tx.write_unknown = !tx.reconciliation_only;
            tx.error += " " + settled.diagnostic;
            if (tx.reconciliation_only)
                tx.error += " Requested action not submitted.";
            return manage(std::move(settled));
        }
        auto step = std::move(*tx.parent);
        if (!status.ok()) {
            tx.error = "Plugin preference write failed (SQLite " + std::to_string(status.system) +
                       ", cleanup " + std::to_string(status.cleanup) + ").";
            return manage(
                tx.management.settle({step.ticket, step.sequence, step.action,
                                      std::move(step.target), pm::WriteRejected{tx.error}}));
        }
        entry.enabled = step.action == pm::Action::commit_enable;
        tx.changed = true;
        manage(tx.management.settle(
            {step.ticket, step.sequence, step.action, std::move(step.target), pm::Fact{true}}));
    }
    void submit_preference(std::optional<bool> desired) const {
        auto& tx = *state->current;
        auto const& entry = state->entries.find(tx.id)->second;
        auto code = state->host->submit_lane<Preference, PreferenceReply>(
            {state->database, tx.id, desired, entry.default_enabled,
             entry.source == pm::Source::third_party
                 ? (entry.community_version.empty() ? entry.channel_version
                                                    : entry.community_version)
                 : std::string{},
             entry.community_version.empty() ? pd::Owner::BundleKind::channel
                                             : pd::Owner::BundleKind::observer},
            [port = continuation](PreferenceReply reply) {
                port->preference_result(std::move(reply));
            });
        if (code != Enqueue::queued)
            preference_result({{pd::Code::unavailable}, {}, SQLITE_ABORT});
    }
    void manage(pm::Step step) const {
        auto& tx = *state->current;
        if (step.code != Code::ok)
            return failure("plugin management receipt rejected");
        tx.parent = step;
        switch (step.action) {
        case pm::Action::done:
            if (tx.management.close(step.ticket) != Code::ok)
                return failure("plugin management close rejected");
            if (step.detail.result == pm::Result::disabled)
                tx.error = "Plugin is disabled. Enable it before attaching.";
            return finish(step.status == Status::ok);
        case pm::Action::stage_enable:
        case pm::Action::restore_enable:
            tx.enabling = step.action == pm::Action::stage_enable;
            return manage(tx.management.settle(
                {step.ticket, step.sequence, step.action, std::move(step.target), pm::Fact{true}}));
        case pm::Action::commit_enable:
        case pm::Action::disable_write:
            return submit_preference(step.action == pm::Action::commit_enable);
        case pm::Action::detach:
            return withdraw();
        case pm::Action::attach:
            if (!state->entries.find(tx.id)->second.channel_version.empty())
                return channel_action(ToolPluginAction::attach);
            return mount(start_mount(tx.id));
        default:
            return failure("unexpected plugin preference operation");
        }
    }
    pa::Step start_mount(std::string id) const {
        auto& tx = *state->current;
        auto& entry = state->entries.find(id)->second;
        tx.path.push_back({id, {}});
        return tx.attachment.begin(
            {++tx.correlation, std::move(id), false, false, true, entry.dependencies});
    }
    pa::Step mount_receipt(pa::Payload payload) const {
        auto& tx = *state->current;
        auto step = std::move(tx.path.back().step);
        return tx.attachment.settle(
            {step.ticket, step.sequence, step.action, std::move(step.target), std::move(payload)});
    }
    // Each frame is an existing Jacquard attachment attempt. Only a
    // physical publication suspends this traversal on the FF lane.
    void mount(pa::Step step) const {
        auto& tx = *state->current;
        for (;;) {
            if (step.code != Code::ok || tx.path.empty())
                return failure("plugin attachment receipt rejected");
            auto& frame = tx.path.back();
            frame.step = step;
            auto found = state->entries.find(step.target);
            switch (step.action) {
            case pa::Action::probe_dependency: {
                bool allowed = available(step.target);
                bool enabled =
                    allowed && (found->second.enabled || (step.target == tx.id && tx.enabling));
                step = mount_receipt(pa::DependencyFacts{allowed, enabled,
                                                         allowed && found->second.attached, false});
                break;
            }
            case pa::Action::attach_dependency:
            case pa::Action::attach_restore:
                if (!available(step.target)) {
                    step = mount_receipt(pa::CallbackReceipt{
                        Status::error, "Dependent requires reconciliation: " + step.target});
                    break;
                }
                step = start_mount(std::move(step.target));
                break;
            case pa::Action::blockers: {
                pa::Names missing;
                for (auto const& dep : found->second.dependencies)
                    if (!available(dep) || !state->entries.find(dep)->second.attached)
                        missing.values.push_back(dep);
                step = mount_receipt(std::move(missing));
                break;
            }
            case pa::Action::attach_self:
                tx.target = frame.id;
                tx.error.clear();
                return stage(true);
            case pa::Action::list_restore: {
                pa::Names names;
                for (auto const& id : state->order)
                    if (state->entries.find(id)->second.suspended_by.contains(frame.id))
                        names.values.push_back(id);
                step = mount_receipt(std::move(names));
                break;
            }
            case pa::Action::probe_restore:
                step = mount_receipt(
                    pa::RestoreFacts{found != state->entries.end(),
                                     found != state->entries.end() && found->second.enabled});
                break;
            case pa::Action::clear_suspension: {
                auto& entry = found->second;
                // A second upstream can disappear while this member is already suspended.
                bool ready = entry.suspended_by.erase(frame.id) && entry.suspended_by.empty() &&
                             !entry.attached;
                if (ready) {
                    for (auto const& dep : entry.dependencies)
                        if (auto found = state->entries.find(dep);
                            found == state->entries.end() || !found->second.attached)
                            entry.suspended_by.insert(dep);
                    ready = entry.suspended_by.empty() &&
                            !std::ranges::any_of(tx.path, [&](auto const& parent) {
                                return parent.id == step.target;
                            });
                    if (ready && !available(step.target))
                        entry.suspended_by.insert(frame.id);
                }
                step = mount_receipt(pa::Cleared{ready});
                break;
            }
            case pa::Action::done: {
                if (step.ticket && tx.attachment.close(step.ticket) != Code::ok)
                    return failure("plugin attachment close rejected");
                auto detail =
                    step.diagnostic.empty() ? std::move(tx.error) : std::move(step.diagnostic);
                tx.path.pop_back();
                if (tx.path.empty()) {
                    tx.error = std::move(detail);
                    return child_done(step.status);
                }
                tx.error.clear();
                step = mount_receipt(pa::CallbackReceipt{step.status, std::move(detail)});
                break;
            }
            }
        }
    }
    void channel_action(ToolPluginAction action) const {
        state->channels.change(state->current->id, action,
                               [owner = continuation](ToolPluginReceipt receipt) {
                                   auto& tx = *owner->state->current;
                                   auto& entry = owner->state->entries.find(tx.id)->second;
                                   if (receipt.generation) {
                                       entry.attached = receipt.attached;
                                       entry.channel_revision = receipt.generation;
                                   }
                                   tx.changed |= receipt.changed;
                                   tx.unloaded |= receipt.logical_unload_committed;
                                   tx.error = std::move(receipt.diagnostic);
                                   owner->child_done(receipt.ok ? Status::ok : Status::error);
                               });
    }
    void withdraw() const {
        if (!state->entries.find(state->current->id)->second.channel_version.empty())
            return channel_action(ToolPluginAction::detach);
        auto& tx = *state->current;
        batch(tx.batch.begin({1, pb::Mode::detach, tx.id, true, nodes()}));
    }
    void batch(pb::Step step) const {
        auto& tx = *state->current;
        if (step.code != pb::Code::ok)
            return failure("plugin retirement order rejected");
        if (step.action == pb::Action::suspend) {
            if (available(step.target))
                state->entries.find(step.target)->second.suspended_by.insert(tx.id);
            step = tx.batch.settle(
                {step.ticket, step.sequence, step.action, std::move(step.target), pb::Completed{}});
        }
        if (step.code != pb::Code::ok)
            return failure("plugin suspension receipt rejected");
        if (step.action == pb::Action::done) {
            if (tx.batch.close(step.ticket) != pb::Code::ok)
                return failure("plugin retirement batch close rejected");
            if (!step.blocked_by.empty())
                tx.error = "Blocked by " + step.blocked_by + ": " + step.diagnostic;
            return child_done(step.status);
        }
        if (step.action != pb::Action::detach)
            return failure("unexpected plugin retirement operation");
        if (!available(step.target))
            return batch(tx.batch.settle(
                {step.ticket, step.sequence, step.action, std::move(step.target),
                 pa::CallbackReceipt{Status::error, "Plugin requires reconciliation"}}));
        tx.target = step.target;
        tx.detaching.emplace(std::move(step));
        bool active = state->entries.find(tx.target)->second.attached;
        retire(
            tx.retirement.begin({1, tx.target, active ? pr::Member::generation : pr::Member::vacant,
                                 active ? state->host->generation() : 0, true, false}));
    }
    void retired(pr::Payload payload) const {
        auto& tx = *state->current;
        auto step = std::move(*tx.retiring);
        retire(tx.retirement.settle(
            {step.ticket, step.sequence, step.action, std::move(step.target), std::move(payload)}));
    }
    void retire(pr::Step step) const {
        if (step.code != Code::ok)
            return failure("plugin retirement receipt rejected");
        auto& tx = *state->current;
        auto& entry = state->entries.find(tx.target)->second;
        tx.retiring = step;
        switch (step.action) {
        case pr::Action::preflight:
            if (entry.attached && state->probes.contains(tx.target))
                return probe_idle();
            break;
        case pr::Action::resume:
        case pr::Action::publish_attached_error:
        case pr::Action::publish_cleanup_failed:
        case pr::Action::finalize:
            break;
        case pr::Action::withdraw:
            return stage(false);
        case pr::Action::commit:
            return publish(false);
        case pr::Action::mark_detached:
            entry.attached = false;
            entry.mount_generation = 0;
            break;
        case pr::Action::cleanup:
            return release(step.detail.membership, false, false);
        case pr::Action::retain_failure:
            entry.cleanup_error = tx.error;
            break;
        case pr::Action::done:
            if (tx.retirement.close(step.ticket) != Code::ok)
                return failure("plugin retirement close rejected");
            if (entry.attached)
                entry.suspended_by.erase(tx.id);
            return batch(
                tx.batch.settle({tx.detaching->ticket, tx.detaching->sequence, tx.detaching->action,
                                 tx.target, pa::CallbackReceipt{step.status, tx.error}}));
        }
        retired(pa::CallbackReceipt{Status::ok, {}});
    }
    void staged(bool attach, Status status) const {
        auto& tx = *state->current;
        if (tx.refresh)
            return finish(status == Status::ok);
        pa::CallbackReceipt receipt{status, tx.error};
        if (!attach)
            return retired(std::move(receipt));
        mount(mount_receipt(std::move(receipt)));
    }
    void stage(bool attach) const {
        auto& tx = *state->current;
        tx.events.reset();
        auto base = state->host->generation();
        state->issued = std::max(state->issued, base);
        if (state->issued == std::numeric_limits<std::uint64_t>::max()) {
            tx.error = "plugin generation exhausted";
            return staged(attach, Status::error);
        }
        tx.candidate = ++state->issued;
        auto prefix = state->entries.find(tx.target)->second.community_version.empty()
                          ? "pal.plugins_builtin."
                          : "pal.community.";
        auto code = state->host->submit_binding(
            ToolBindingChange{base, tx.candidate, prefix + tx.target + ".native_tools", attach,
                              attach && tx.enabling && tx.id == tx.target, tx.refresh,
                              state->entries.find(tx.target)->second.discovered},
            [port = continuation, attach, base](ToolBindingOutcome result) {
                port->on_stage(attach, base, std::move(result));
            });
        if (code != Enqueue::queued)
            on_stage(attach, base,
                     std::string(code == Enqueue::full
                                     ? "Execution busy. Settle outstanding calls before switching."
                                     : "plugin staging not submitted"));
    }
    void on_stage(bool attach, std::uint64_t base, ToolBindingOutcome result) const {
        auto& tx = *state->current;
        if (auto* error = std::get_if<std::string>(&result)) {
            tx.error = std::move(*error);
            return staged(attach, Status::error);
        }
        auto* candidate = std::get_if<ToolFacetManifest>(&result);
        auto* binding = std::get_if<TaskBinding>(&result);
        if (binding && state->task_events.plugin == tx.target && state->task_events.sink &&
            bool(binding->source) == attach) {
            candidate = &binding->manifest;
            tx.events.emplace(std::move(binding->source));
        }
        if (!candidate || (state->task_events.plugin == tx.target && !tx.events) ||
            candidate->generation != tx.candidate || state->host->generation() != base) {
            tx.error = "plugin staging generation mismatch";
            return release(tx.candidate, attach, true);
        }
        if (state->extension.owns(tx.target)) {
            auto& offer = candidate->extension;
            if (!offer || offer->id != tx.target || attach != !offer->offered.empty() ||
                (attach && !candidate->idle_probes.contains(tx.target)) ||
                (!attach && !tx.idle_confirmed)) {
                tx.error = "Missing execution provider declaration or idle proof";
                return release(tx.candidate, attach, true);
            }
            // The builtin owns no persistent jobs. Its calls and custody have
            // already drained under the owner-loop admission fence.
            tx.switch_ticket =
                state->extension.prepare(tx.candidate, std::move(offer->offered), false);
            if (!tx.switch_ticket) {
                tx.error =
                    "Execution provider contract mismatch. Verify the installed package before retrying.";
                return release(tx.candidate, attach, true);
            }
        } else if (candidate->extension) {
            tx.error = "Unrelated execution provider change";
            return release(tx.candidate, attach, true);
        }
        tx.staged.emplace(std::move(*candidate));
        if (attach)
            return publish(true);
        staged(false, Status::ok);
    }
    void release_view(std::string id, std::uint64_t old) const {
        auto settled = [port = continuation, old, id = std::move(id)](ToolBindingOutcome result) {
            auto* receipt = std::get_if<ToolBindingReleased>(&result);
            if (receipt && receipt->generation == old)
                return;
            auto* detail = std::get_if<std::string>(&result);
            auto& error = port->state->entries.find(id)->second.cleanup_error;
            if (!error.empty())
                error += "; ";
            error += detail ? *detail : "catalogue retirement receipt mismatch";
            std::fputs("tool catalogue retirement failed, provider requires reconciliation\n",
                       stderr);
        };
        if (state->host->submit_binding(ToolBindingRelease{old}, settled) != Enqueue::queued)
            settled(std::string("catalogue retirement not submitted"));
    }
    void publish(bool attach) const {
        auto& tx = *state->current;
        if (tx.refresh) {
            // A sibling delivery can pin the old table until this batch completes.
            // The provider stays mounted. Its obsolete view drains independently.
            auto error =
                state->host->publish_routes(state->host->generation(), std::move(*tx.staged),
                                            [port = continuation, id = tx.id](std::uint64_t old) {
                                                port->release_view(id, old);
                                            });
            if (error) {
                tx.error = std::move(error->diagnostic);
                return release(tx.candidate, true, true);
            }
            tx.changed = true;
            auto& entry = state->entries.find(tx.id)->second;
            tx.error = entry.cleanup_error;
            return finish(tx.error.empty());
        }
        auto error = state->host->publish_routes(
            state->host->generation(), std::move(*tx.staged),
            [port = continuation, attach](std::uint64_t old) { port->published(attach, old); },
            std::move(tx.events));
        if (error) {
            tx.error = std::move(error->diagnostic);
            if (tx.switch_ticket && !state->extension.reject(*tx.switch_ticket))
                tx.error += "; provider rollback refused";
            tx.switch_ticket.reset();
            return release(tx.candidate, attach, true);
        }
    }
    void published(bool attach, std::uint64_t old) const {
        auto& tx = *state->current;
        tx.changed = true;
        if (!attach) {
            tx.unloaded = tx.id == tx.target;
            return staged(false, Status::ok);
        }
        auto& entry = state->entries.find(tx.target)->second;
        entry.attached = true;
        entry.mount_generation = tx.candidate;
        entry.suspended_by.clear();
        release(old, true, false);
    }
    void release(std::uint64_t id, bool attach, bool rollback) const {
        auto code = state->host->submit_binding(
            ToolBindingRelease{id},
            [port = continuation, id, attach, rollback](ToolBindingOutcome result) {
                port->released(id, attach, rollback, std::move(result));
            });
        if (code != Enqueue::queued)
            released(id, attach, rollback, std::string("plugin cleanup not submitted"));
    }
    void released(std::uint64_t id, bool attach, bool rollback, ToolBindingOutcome result) const {
        auto& tx = *state->current;
        auto* receipt = std::get_if<ToolBindingReleased>(&result);
        bool ok = receipt && receipt->generation == id;
        if (!ok) {
            if (!tx.error.empty())
                tx.error += "; ";
            auto* error = std::get_if<std::string>(&result);
            tx.error += error ? *error : "plugin cleanup receipt mismatch";
            state->entries.find(tx.target)->second.cleanup_error = tx.error;
        }
        if (attach || rollback)
            return staged(attach, ok && !rollback ? Status::ok : Status::error);
        pr::Errors errors;
        if (!ok)
            errors.values.push_back(tx.error);
        retired(std::move(errors));
    }
    // A fresh view of the same attachment borrows its callbacks and cleanup.
    // Publish with the same validation and generation drain as a new mount.
    void refresh(std::string id, std::uint64_t base, Finish done) const {
        auto found = state->entries.find(id);
        if (!state->replacement_job.empty() || state->current || state->review_pending ||
            state->control_done || base != state->host->generation() || !available(id) ||
            !found->second.attached || !found->second.channel_version.empty()) {
            ToolPluginReceipt refused{};
            refused.diagnostic = "tool catalogue refresh unavailable or stale";
            return done(std::move(refused));
        }
        auto& tx = state->current.emplace();
        tx.refresh = true;
        tx.id = id;
        tx.target = std::move(id);
        tx.finish = std::move(done);
        stage(true);
    }
    bool manages(std::string id) const {
        return state->entries.contains(id);
    }
    Enqueue begin(std::string id, ToolPluginAction action, Finish done, std::string job = {},
                  bool recovering = false) const {
        if (job != state->replacement_job || (!job.empty() && id != state->replacement_id))
            return Enqueue::full;
        auto found = state->entries.find(id);
        if (!done || static_cast<unsigned>(action) > 4)
            return Enqueue::invalid;
        if (state->current || state->review_pending || state->control_done)
            return Enqueue::full;
        if (found == state->entries.end())
            return Enqueue::invalid;
        if (!recovering && action != ToolPluginAction::attach)
            state->watches.erase(id);
        bool channel = !found->second.channel_version.empty();
        if (channel) {
            if (!state->host->reserve_continuation())
                return Enqueue::closed;
            done = [owner = continuation,
                    done = std::move(done)](ToolPluginReceipt receipt) mutable {
                owner->state->host->settle_channel_change(std::move(done), std::move(receipt));
            };
        }
        auto& entry = found->second;
        state->current.emplace();
        auto& tx = *state->current;
        tx.id = std::move(id);
        tx.finish = std::move(done);
        if (auto prior = state->unconfirmed.extract(tx.id); prior) {
            auto next = std::move(tx.finish);
            tx = std::move(prior.mapped());
            tx.finish = std::move(next);
            tx.changed = tx.unloaded = false;
            tx.reconciliation_only = true;
            submit_preference(std::nullopt);
        } else if (!entry.cleanup_error.empty())
            failure(entry.cleanup_error);
        else if (channel && entry.enabled && action == ToolPluginAction::reload)
            channel_action(action);
        else if (action == ToolPluginAction::detach)
            withdraw();
        else
            manage(tx.management.begin(
                {1,
                 action == ToolPluginAction::attach    ? pm::Mode::attach
                 : action == ToolPluginAction::enable  ? pm::Mode::enable
                 : action == ToolPluginAction::disable ? pm::Mode::disable
                                                       : pm::Mode::reload,
                 tx.id,
                 {entry.source, false, entry.enabled, entry.attached, entry.attached, false,
                  !entry.enabled, channel || !entry.community_version.empty()}}));
        return Enqueue::queued;
    }
};
}
