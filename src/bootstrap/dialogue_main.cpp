#ifdef PAL_NATIVE_PHYSICAL_LANGUAGE
#include "physical_language_loader.hpp"
#endif
#include "dialogue.hpp"
#include "dialogue_ingress.hpp"
#include "dialogue_host.hpp"
#include "local_socket.hpp"
#ifdef PAL_NATIVE_COMMON_TEXT
#include "resident_bootstrap.hpp"
#endif
#include "dialogue_presentation.hpp"
#include "receipt_watch.hpp"
#include <functional>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <unistd.h>
#include <uv.h>

namespace pal::native_v1::bootstrap {
using namespace presentation;
namespace {
namespace m = model;
namespace p = persistence;
using Json = ir::Json;
bool emit(Json value) {
    auto text = value.dump(-1, ' ', false, Json::error_handler_t::replace);
    return std::fputs(text.c_str(), stdout) >= 0 && std::fputc('\n', stdout) != EOF &&
           std::fflush(stdout) == 0;
}
bool delivery_diagnostic(LocalDeliveryAdmission admission) {
    return admission.accepted() ||
           emit({{"event", admission.kind == LocalDeliveryKind::preview ? "presentation_failed"
                                                                        : "delivery_failed"},
                 {"accepted", false},
                 {"code", static_cast<int>(admission.code)},
                 {"scope", admission.route.scope},
                 {"request", admission.route.request},
                 {"total", admission.total}});
}
bool delivery_diagnostic(LocalDeliveryReceipt receipt) {
    return receipt.code == LocalDeliveryCode::ok ||
           emit({{"event", receipt.kind == LocalDeliveryKind::preview ? "presentation_failed"
                                                                      : "delivery_failed"},
                 {"accepted", true},
                 {"code", static_cast<int>(receipt.code)},
                 {"scope", receipt.route.scope},
                 {"request", receipt.route.request},
                 {"written", receipt.written},
                 {"total", receipt.total},
                 {"system", receipt.system},
                 {"cleanup", receipt.cleanup},
                 {"preview_bytes", receipt.preview_bytes}});
}
int error(std::string stage) {
    emit({{"event", "error"}, {"stage", std::move(stage)}});
    return 1;
}
int local_hub_error(std::string stage, LocalHubFailure failure) {
    Json value{{"event", "error"},
               {"stage", std::move(stage)},
               {"hub_stage", static_cast<unsigned>(failure.stage)}};
    if (failure.hub)
        value["hub_code"] = static_cast<unsigned>(*failure.hub);
    if (failure.compensation)
        value["hub_compensation"] = static_cast<unsigned>(*failure.compensation);
    emit(std::move(value));
    return 1;
}
enum class SocketStartCode { ok, human_socket, configuration_socket, signals };
class Consumer final : public DialogueJoiner {
    uv_loop_t loop_{};
    bool ready_ = uv_loop_init(&loop_) == 0;
    std::optional<DialogueIngress> ingress_;
    std::unique_ptr<LocalHumanSocket> socket_;
    std::optional<LocalHubFailure> human_hub_start_, human_hub_close_;
    std::unique_ptr<LocalConfigurationSocket> configuration_;
    bool configuration_ok_ = true;
    struct StopWatch {
        uv_signal_t handle{};
        bool initialized = false, joined = false;
    };
    std::array<StopWatch, 2> signals_;
    bool stopping_ = false;
    std::optional<HumanReplyRoute> presentation_route_;
    std::string preview_prefix_;
    bool preview_paused_ = false, presentation_ok_ = true;
    struct SidePresentation {
        HumanReplyRoute route;
        std::string request;
        std::string prefix;
        bool paused = false;
        std::optional<DialogueWait> wait;
    };
    std::optional<SidePresentation> side_;
    void complete_side(HumanReply);

    void collect_socket_receipts() {
        if (!socket_)
            return;
        while (auto receipt = socket_->take_delivery())
            presentation_ok_ = delivery_diagnostic(std::move(*receipt)) && presentation_ok_;
    }
    bool service_configuration(ConfigurationPort& owner) {
        if (!configuration_ || stopping_ || !configuration_ok_)
            return false;
        // Bounded work per owner-loop service opportunity. The separate
        // listener has no path into model, History or human command dispatch.
        for (unsigned i = 0; i < 8; ++i) {
            auto input = configuration_->take();
            if (auto* request = std::get_if<LocalConfigurationMessage>(&input)) {
                auto response = configuration_response(
                    request->refresh ? ConfigurationReply{ConfigurationUnavailable{}}
                    : request->swap  ? owner.memory_swap_status(std::move(*request->swap), *this)
                    : request->cache ? owner.cache_configuration(std::move(*request->cache), *this)
                                     : owner.configuration(request->query, *this));
                auto receipt = configuration_->deliver(
                    request->route, std::move(request->request_id), std::move(response));
                configuration_ok_ = delivery_diagnostic(std::move(receipt)) && configuration_ok_;
            } else if (auto* received = std::get_if<LocalDeliveryReceipt>(&input)) {
                configuration_ok_ = delivery_diagnostic(std::move(*received)) && configuration_ok_;
            } else if (auto* admission = std::get_if<LocalDeliveryAdmission>(&input)) {
                configuration_ok_ = delivery_diagnostic(std::move(*admission)) && configuration_ok_;
            } else {
                auto code = std::get<LocalSocketError>(input);
                if (code == LocalSocketError::pending)
                    return configuration_->ready();
                if (code == LocalSocketError::listener_failed ||
                    code == LocalSocketError::stopped) {
                    configuration_ok_ = false;
                    stopping_ = true;
                    return false;
                }
            }
        }
        return true;
    }
    void preview_at(HumanReplyRoute route, std::string& prefix, bool& paused, std::string text) {
        if (!socket_ || paused || text.empty())
            return;
        collect_socket_receipts();
        constexpr std::size_t limit = 16 * 1024 * 1024;
        if (text.size() > limit - prefix.size()) {
            paused = true;
            return;
        }
        auto admitted = socket_->present_delta(route, text);
        if (admitted.accepted())
            prefix += text;
        // Optional previews stop at the first unavailable slice. The exact
        // canonical remainder is delivered only after the terminal.
        else
            paused = true;
    }
    void preview(std::string text, bool side) {
        if (side) {
            if (side_)
                preview_at(side_->route, side_->prefix, side_->paused, std::move(text));
        } else if (presentation_route_)
            preview_at(*presentation_route_, preview_prefix_, preview_paused_, std::move(text));
    }
    bool service_immediate(DialogueOwner& owner, DialogueTicket ticket, HumanSideIngress* ingress,
                           bool side_only) {
        if (stopping_ || !socket_ || (!presentation_route_ && !side_))
            return false;
        auto interrupt_allowed = ticket.operation == DialogueOperation::preflight ||
                                 ticket.operation == DialogueOperation::prepare ||
                                 ticket.operation == DialogueOperation::submit_generation ||
                                 ticket.operation == DialogueOperation::accept_draft ||
                                 ticket.operation == DialogueOperation::open ||
                                 ticket.operation == DialogueOperation::observe ||
                                 ticket.operation == DialogueOperation::join;
        if (auto request =
                socket_->take_immediate(interrupt_allowed, ingress && !side_ && !side_only)) {
            if (request->command == HumanImmediateControl::side_question) {
                // The mailbox has admitted a distinct, exact peer route. Only
                // the scoped human text contract can start this operation.
                side_.emplace(SidePresentation{request->message.envelope.route,
                                               std::move(request->message.request_id)});
                auto opening = ingress->begin(
                    owner, {std::get<std::string>(std::move(request->message.envelope.input)),
                            side_->route.scope});
                if (auto* step = std::get_if<DialogueStep>(&opening)) {
                    if (auto* wait = std::get_if<DialogueWait>(step))
                        side_->wait.emplace(std::move(*wait));
                    else
                        complete_side(human_text_result(std::move(*step)));
                } else if (auto* failure = std::get_if<HumanFailed>(&opening))
                    complete_side(std::move(*failure));
                else
                    complete_side(std::get<HumanRefused>(std::move(opening)));
                return true;
            }
            channel::HumanFrames frames;
            if (request->command == HumanImmediateControl::status) {
                auto result = owner.status();
                if (auto* refused = std::get_if<DialogueFault>(&result))
                    frames.emplace_back(channel::PresentationFailure{channel::FailureKind::terminal,
                                                                     fault_json(*refused).dump()});
                else {
                    auto view = std::get<DialogueStatus>(std::move(result));
                    view.queued_messages = socket_->buffered_messages();
                    frames.emplace_back(channel::TextDelta{status_json(std::move(view)).dump()});
                    frames.emplace_back(channel::Completed{channel::CompletionKind::control,
                                                           channel::FinishReason::stop});
                }
            } else {
                auto stopped = owner.stop(ticket);
                if (stopped)
                    frames.emplace_back(channel::PresentationFailure{channel::FailureKind::terminal,
                                                                     fault_json(stopped).dump()});
                else {
                    frames.emplace_back(
                        channel::TextDelta{"Interrupt requested for the current turn."});
                    frames.emplace_back(channel::Completed{channel::CompletionKind::control,
                                                           channel::FinishReason::stop});
                    if (side_only && side_)
                        side_->paused = true;
                    else
                        preview_paused_ = true;
                }
            }
            auto admission = socket_->deliver_immediate(request->message.envelope.route,
                                                        std::move(request->message.request_id),
                                                        std::move(frames));
            presentation_ok_ = delivery_diagnostic(std::move(admission)) && presentation_ok_;
            return true;
        }
        return false;
    }

  public:
    Consumer() = default;
    Consumer(Consumer const&) = delete;
    ~Consumer() {
        if (!close_input())
            std::fputs("native dialogue input cleanup failed\n", stderr);
        if (ready_ && uv_loop_close(&loop_)) {
            std::fputs("native dialogue libuv loop not physically closed\n", stderr);
            std::terminate();
        }
    }
    bool start_input() {
        if (!ready_ || ingress_)
            return false;
        ingress_.emplace(&loop_);
        return ingress_->start(STDIN_FILENO);
    }
    bool close_input() noexcept {
        bool ok = configuration_ok_ && !human_hub_close_;
        if (configuration_) {
            ok = configuration_->close() && ok;
            configuration_.reset();
        }
        if (socket_) {
            human_hub_close_ = socket_->close();
            ok = !human_hub_close_ && ok;
            socket_.reset();
        }
        if (ingress_) {
            ok = ingress_->close() && ok;
            ingress_.reset();
        }
        for (auto& signal : signals_) {
            if (!signal.initialized)
                continue;
            if (uv_signal_stop(&signal.handle))
                ok = false;
            signal.handle.data = &signal;
            uv_close(reinterpret_cast<uv_handle_t*>(&signal.handle),
                     [](uv_handle_t* h) { static_cast<StopWatch*>(h->data)->joined = true; });
        }
        for (auto& signal : signals_) {
            if (!signal.initialized)
                continue;
            while (!signal.joined)
                if (!uv_run(&loop_, UV_RUN_ONCE) && !signal.joined)
                    std::terminate();
            signal.initialized = false;
        }
        return ok;
    }
    SocketStartCode start_socket(std::string root) {
        if (!ready_ || ingress_ || socket_)
            return SocketStartCode::human_socket;
        socket_ = std::make_unique<LocalHumanSocket>(&loop_);
        human_hub_start_ = socket_->start(root);
        if (human_hub_start_)
            return SocketStartCode::human_socket;
        configuration_ = std::make_unique<LocalConfigurationSocket>(&loop_);
        if (!configuration_->start(std::move(root)))
            return SocketStartCode::configuration_socket;
        constexpr std::array<int, 2> kinds{SIGINT, SIGTERM};
        for (std::size_t i = 0; i < signals_.size(); ++i) {
            auto& signal = signals_[i];
            if (uv_signal_init(&loop_, &signal.handle))
                return SocketStartCode::signals;
            signal.initialized = true;
            signal.handle.data = this;
            if (uv_signal_start(
                    &signal.handle,
                    [](uv_signal_t* h, int) { static_cast<Consumer*>(h->data)->stopping_ = true; },
                    kinds[i]))
                return SocketStartCode::signals;
        }
        return SocketStartCode::ok;
    }
    [[nodiscard]] std::optional<LocalHubFailure> human_hub_start() const noexcept {
        return human_hub_start_;
    }
    [[nodiscard]] std::optional<LocalHubFailure> human_hub_close() const noexcept {
        return human_hub_close_;
    }
    LocalSocketInput next_socket(ConfigurationPort& owner) {
        if (!socket_)
            return LocalSocketError::listener_failed;
        for (;;) {
            if (stopping_)
                return configuration_ok_ ? LocalSocketError::stopped
                                         : LocalSocketError::listener_failed;
            auto more_configuration = service_configuration(owner);
            if (!configuration_ok_)
                return LocalSocketError::listener_failed;
            if (stopping_)
                return LocalSocketError::stopped;
            auto next = socket_->take();
            auto* status = std::get_if<LocalSocketError>(&next);
            if (!status || *status == LocalSocketError::listener_failed)
                return next;
            if (*status == LocalSocketError::again || more_configuration || socket_->ready() ||
                (configuration_ && configuration_->ready())) {
                // Buffered administrative frames must not starve physical
                // outbox or stop callbacks while the adapter has more work.
                uv_run(&loop_, UV_RUN_NOWAIT);
                continue;
            }
            // The listener callback can pause the last active watcher. Retry
            // the owner-side accept before interpreting loop idleness.
            if (!uv_run(&loop_, UV_RUN_ONCE) && !uv_loop_alive(&loop_)) {
                auto after = socket_->take();
                if (auto* code = std::get_if<LocalSocketError>(&after);
                    code && *code == LocalSocketError::pending && !uv_loop_alive(&loop_))
                    return LocalSocketError::listener_failed;
                if (!std::holds_alternative<LocalSocketError>(after) ||
                    std::get<LocalSocketError>(after) == LocalSocketError::listener_failed)
                    return after;
            }
        }
    }
    std::optional<std::size_t> buffered_messages() const {
        return socket_ ? std::optional<std::size_t>(socket_->buffered_messages()) : std::nullopt;
    }
    bool begin_presentation(HumanReplyRoute route) {
        if (!socket_ || presentation_route_ || !route.scope || !route.request)
            return false;
        presentation_route_ = route;
        preview_prefix_.clear();
        preview_paused_ = false;
        presentation_ok_ = true;
        return true;
    }
    std::pair<std::string, bool> finish_presentation() {
        collect_socket_receipts();
        presentation_route_.reset();
        return {std::move(preview_prefix_), presentation_ok_};
    }
    LocalDeliveryAdmission deliver(HumanReplyRoute route, std::string request,
                                   channel::HumanFrames frames) {
        return socket_ ? socket_->deliver(route, std::move(request), std::move(frames))
                       : LocalDeliveryAdmission{LocalDeliveryCode::wrong_route, route};
    }
    bool drain_socket() {
        if (!socket_)
            return true;
        bool ok = configuration_ok_;
        auto collect = [&] {
            while (auto receipt = socket_->take_delivery())
                ok = delivery_diagnostic(std::move(*receipt)) && ok;
            if (configuration_)
                while (auto receipt = configuration_->take_delivery())
                    ok = delivery_diagnostic(std::move(*receipt)) && ok;
        };
        auto pending = [&] {
            return socket_->output_pending() ||
                   (configuration_ && configuration_->output_pending());
        };
        for (;;) {
            collect();
            if (!pending())
                return ok;
            if (!uv_run(&loop_, UV_RUN_ONCE)) {
                collect();
                if (pending())
                    return false;
            }
        }
    }
    InputLine next_input() {
        if (!ingress_)
            return InputEnd::invalid;
        for (;;) {
            auto value = ingress_->take();
            if (!std::holds_alternative<InputPending>(value))
                return value;
            if (!uv_run(&loop_, UV_RUN_ONCE)) {
                auto terminal = ingress_->take();
                return std::holds_alternative<InputPending>(terminal) ? InputLine(InputEnd::invalid)
                                                                      : terminal;
            }
        }
    }
    int wait_identity(int fd) override {
        if (!ready_ || fd < 0)
            return UV_EINVAL;
        ReceiptWatch watch(&loop_);
        if (auto code = watch.arm(fd))
            return code;
        // The storage domain owns its SQLite lane. Only join its physical
        // wake; do not reenter that owner or consume another receipt here.
        while (!watch.ready()) {
            if (!uv_run(&loop_, UV_RUN_ONCE) && !watch.ready())
                std::terminate();
            collect_socket_receipts();
        }
        return watch.take();
    }
    std::optional<DialogueStep> finish(DialogueOwner& owner, DialogueStep step) override {
        return join(owner, std::move(step), {});
    }
    std::optional<DialogueStep>
    finish_with_configuration(DialogueOwner& owner, DialogueStep step,
                              ConfigurationPort& configuration) override {
        return join(owner, std::move(step), std::ref(configuration));
    }
    std::optional<DialogueStep>
    finish_text_with_configuration(DialogueOwner& owner, DialogueStep step,
                                   HumanSideIngress& ingress,
                                   ConfigurationPort& configuration) override {
        return join(owner, std::move(step), std::ref(configuration), socket_ ? &ingress : nullptr);
    }
    std::optional<DialogueStep>
    finish_side_with_configuration(DialogueOwner& owner, DialogueStep step,
                                   ConfigurationPort& configuration) override {
        return join(owner, std::move(step), std::ref(configuration), nullptr, true);
    }
    // After a durable ordinary terminal, the remaining side ticket is
    // still owned by DialogueOwner, not by its now-finished human call.
    bool drain_side(HumanDialogueHost& host) {
        if (!side_)
            return true;
        if (!side_->wait)
            return false;
        auto wait = std::move(*side_->wait);
        side_->wait.reset();
        auto result = host.finish_side(*this, std::move(wait));
        complete_side(std::move(result));
        return presentation_ok_;
    }
    std::optional<DialogueStep>
    join(DialogueOwner& owner, DialogueStep step,
         std::optional<std::reference_wrapper<ConfigurationPort>> configuration,
         HumanSideIngress* ingress = nullptr, bool side_only = false) {
        if (!ready_)
            return {};
        ReceiptWatch main_watch(&loop_), side_watch(&loop_);
        for (;;) {
            if (auto* opened = std::get_if<DialogueOpened>(&step)) {
                if (!side_only)
                    (void)service_immediate(owner, opened->ticket, nullptr, false);
                step = owner.preflight(opened->ticket);
                continue;
            }
            if (auto* prepared = std::get_if<DialoguePrepared>(&step)) {
                // Preparation is a joined read-only operation. At this explicit
                // boundary the enclosing human turn may latch one already-buffered
                // interrupt before consuming its own submission receipt.
                if (!side_only)
                    (void)service_immediate(owner, prepared->ticket, ingress, false);
                step = owner.submit(prepared->ticket);
                continue;
            }
            if (auto* draft = std::get_if<DialogueDraft>(&step)) {
                if (!side_only)
                    (void)service_immediate(owner, draft->ticket, ingress, false);
                step = owner.accept(draft->ticket);
                continue;
            }
            if (auto* closing = std::get_if<DialogueCloseReady>(&step)) {
                step = owner.close_turn(closing->ticket);
                continue;
            }
            auto* wait = std::get_if<DialogueWait>(&step);
            if (!wait)
                break;
            if (!main_watch.active()) {
                if (wait->delta) {
                    preview(std::move(wait->delta->text), side_only);
                    wait->delta.reset();
                }
                if (main_watch.arm(wait->fd))
                    return {};
            }
            bool side_progress = false;
            if (!side_only && side_ && side_->wait) {
                auto* pending = &*side_->wait;
                if (!side_watch.active()) {
                    if (pending->delta) {
                        preview(std::move(pending->delta->text), true);
                        pending->delta.reset();
                    }
                    if (side_watch.arm(pending->fd))
                        return {};
                }
                if (side_watch.ready()) {
                    if (side_watch.take())
                        return {};
                    side_progress = true;
                    auto next = owner.advance(pending->ticket);
                    if (auto* wait = std::get_if<DialogueWait>(&next))
                        side_->wait.emplace(std::move(*wait));
                    else
                        complete_side(human_text_result(std::move(next)));
                }
            }
            if (main_watch.ready()) {
                if (main_watch.take())
                    return {};
                step = owner.advance(wait->ticket);
                continue;
            }
            if (side_progress)
                continue;
            // The callbacks only mark physical readiness; owner steps are
            // consumed here. Configuration may itself drive libuv, so
            // recheck both watches before sleeping.
            auto more_configuration = configuration && service_configuration(configuration->get());
            if (main_watch.ready() || side_watch.ready())
                continue;
            auto more_human = service_immediate(owner, wait->ticket, ingress, side_only);
            if (main_watch.ready() || side_watch.ready() || more_human) {
                uv_run(&loop_, UV_RUN_NOWAIT);
                collect_socket_receipts();
                continue;
            }
            if (!uv_run(&loop_, more_configuration ? UV_RUN_NOWAIT : UV_RUN_ONCE) &&
                !main_watch.ready() && !side_watch.ready()) {
                std::fputs("native dialogue receipt watch not joined\n", stderr);
                std::terminate();
            }
            collect_socket_receipts();
        }
        return step;
    }
};
void Consumer::complete_side(HumanReply reply) {
    if (!side_)
        std::terminate();
    collect_socket_receipts();
    auto local = std::move(*side_);
    side_.reset();
    std::vector<DisplayEvent> events;
    auto shown = present(
        [&events](DisplayKind kind, Json event) {
            events.push_back({kind, std::move(event)});
            return true;
        },
        std::move(reply));
    auto admitted =
        socket_->deliver_immediate(local.route, std::move(local.request),
                                   human_frames(std::move(events), shown, std::move(local.prefix)));
    presentation_ok_ = delivery_diagnostic(std::move(admitted)) && presentation_ok_;
}
} // namespace

int run_dialogue(std::string root, std::optional<std::string> manifest, bool socket) {
    Consumer consumer;
    auto startup = HumanDialogueHost::open(root, std::move(manifest), consumer, socket);
    if (auto* failure = std::get_if<HumanStartupFailure>(&startup))
        return startup_error(std::move(*failure), emit);
    auto ready = std::get<HumanHostReady>(std::move(startup));
    auto session = [&]() -> int {
        if (socket) {
            switch (consumer.start_socket(std::move(root))) {
            case SocketStartCode::ok:
                break;
            case SocketStartCode::human_socket:
                if (auto fault = consumer.human_hub_start())
                    return local_hub_error("socket", *fault);
                return error("socket");
            case SocketStartCode::configuration_socket:
                return error("configuration_socket");
            case SocketStartCode::signals:
                return error("socket_signals");
            }
        }
        if (!emit({{"event", "ready"},
                   {"restored", ready.restored.restored},
                   {"checkpoint", ready.restored.sequence},
                   {"endpoint", ready.selection.setting.view->active.value_or("")},
                   {"effort", ready.selection.setting.view->effort}}))
            return 1;
        if (socket) {
            for (;;) {
                auto input = consumer.next_socket(*ready.host);
                if (auto* receipt = std::get_if<LocalDeliveryReceipt>(&input)) {
                    if (!delivery_diagnostic(std::move(*receipt)))
                        return 1;
                    continue;
                }
                if (auto* admission = std::get_if<LocalDeliveryAdmission>(&input)) {
                    if (!delivery_diagnostic(std::move(*admission)))
                        return 1;
                    continue;
                }
                auto* message = std::get_if<LocalSocketMessage>(&input);
                if (!message)
                    return std::get<LocalSocketError>(input) == LocalSocketError::stopped
                               ? 0
                               : error("socket_receive");
                if (message->interaction) {
                    auto admitted = consumer.deliver(
                        message->envelope.route, std::move(message->request_id),
                        {channel::PresentationFailure{
                            channel::FailureKind::terminal,
                            "interaction is unavailable or the selection is invalid"}});
                    if (!delivery_diagnostic(std::move(admitted)))
                        return 1;
                    continue;
                }
                if (!consumer.begin_presentation(message->envelope.route))
                    return error("socket_presentation");
                auto delivery = ready.host->consume(consumer, std::move(message->envelope));
                auto [prefix, presentation_ok] = consumer.finish_presentation();
                if (auto* status = std::get_if<DialogueStatus>(&delivery.reply))
                    status->queued_messages = consumer.buffered_messages();
                std::vector<DisplayEvent> events;
                auto shown = present(
                    [&events](DisplayKind kind, Json event) {
                        events.push_back({kind, std::move(event)});
                        return true;
                    },
                    std::move(delivery.reply));
                auto admitted =
                    consumer.deliver(delivery.route, std::move(message->request_id),
                                     human_frames(std::move(events), shown, std::move(prefix)));
                auto delivered = delivery_diagnostic(std::move(admitted));
                auto side_drained = consumer.drain_side(*ready.host);
                if (!delivered || !presentation_ok || !side_drained)
                    return 1;
                if (shown == DisplayResult::failed)
                    return 1;
                if (shown == DisplayResult::quit)
                    return 0;
            }
        }
        if (!consumer.start_input())
            return error("stdin");
        // stdin is one admitted actor scope for this process. Correlation is
        // assigned by the adapter, not parsed out of human/model text.
        std::uint64_t request = 0;
        for (;;) {
            auto next = consumer.next_input();
            if (auto* end = std::get_if<InputEnd>(&next)) {
                if (*end == InputEnd::invalid)
                    return error("stdin");
                break;
            }
            auto* text = std::get_if<std::string>(&next);
            if (!text)
                return error("stdin");
            HumanReplyRoute route{1, ++request};
            if (!route.request)
                return error("stdin_correlation");
            auto delivery = ready.host->consume(consumer, {route, std::move(*text)});
            if (delivery.route != route)
                return error("stdin_correlation");
            auto shown = present([](DisplayKind, Json value) { return emit(std::move(value)); },
                                 std::move(delivery.reply));
            if (shown == DisplayResult::failed)
                return 1;
            if (shown == DisplayResult::quit)
                break;
        }
        return 0;
    }();
    auto output_drained = consumer.drain_socket();
    auto input_closed = consumer.close_input();
    auto closed = ready.host->close();
    if (closed.configuration_directory) {
        auto route = *closed.configuration_directory;
        emit({{"event", "error"},
              {"stage", "configuration_close"},
              {"configuration_stage", static_cast<int>(route.stage)},
              {"module_code", static_cast<int>(route.module)},
              {"port_code", static_cast<int>(route.port)}});
        return 1;
    }
    if (!closed.controls_closed)
        return error("control_close");
    if (!closed.memory_inspection.ok()) {
        emit({{"event", "error"},
              {"stage", "memory_inspection_close"},
              {"system", closed.memory_inspection.system},
              {"cleanup", closed.memory_inspection.cleanup}});
        return 1;
    }
    if (!closed.dialogue.closed) {
        emit({{"event", "error"},
              {"stage", "close"},
              {"fault", fault_json(closed.dialogue.failure)}});
        return 1;
    }
    if (!closed.lease.ok()) {
        emit({{"event", "error"},
              {"stage", "lease_close"},
              {"package_cleanup", closed.lease.package},
              {"root_cleanup", closed.lease.root}});
        return 1;
    }
    if (!input_closed) {
        if (auto fault = consumer.human_hub_close())
            return local_hub_error("socket_close", *fault);
        return error(socket ? "socket_close" : "stdin_close");
    }
    if (!output_drained)
        return error("socket_output_join");
    if (session != 0)
        return session;
    return emit({{"event", "closed"}}) ? 0 : 1;
}
#ifdef PAL_NATIVE_COMMON_TEXT
int run_common_dialogue(std::string root, std::optional<std::string> deployment,
                        channel::LocalMountMode mode, std::optional<std::string> language,
                        std::optional<std::string> installed_python,
                        std::vector<std::string> installed_paths, bool enable_tools) {
    std::optional<LanguageComposition> composition;
    std::unique_ptr<LanguagePortFactory> installed_ports;
#ifdef PAL_NATIVE_PHYSICAL_LANGUAGE
    if (language) {
        auto loaded = load_physical_language_registry(std::move(*language));
        if (auto* failure = std::get_if<LanguageLoadCode>(&loaded)) {
            emit({{"event", "error"},
                  {"stage", "physical_language_registry"},
                  {"code", static_cast<int>(*failure)}});
            return 1;
        }
        composition.emplace(std::get<LanguageComposition>(std::move(loaded)));
    } else if (installed_python) {
        auto loaded = load_physical_language_ports({*installed_python, installed_paths});
        if (auto* fault = std::get_if<LanguageLoadCode>(&loaded)) {
            emit({{"event", "error"},
                  {"stage", "installed_language_image"},
                  {"code", static_cast<int>(*fault)}});
            return 1;
        }
        installed_ports = std::get<std::unique_ptr<LanguagePortFactory>>(std::move(loaded));
    }
#else
    if (language || installed_python || !installed_paths.empty())
        return 2;
#endif
    std::optional<InstalledComposition> installed;
    if (installed_ports) {
        std::string source;
        for (auto& path : installed_paths) {
            if (::access((path + "/pal/__init__.py").c_str(), F_OK) == 0) {
                source = std::move(path);
                break;
            }
            if (errno != ENOENT) {
                emit(
                    {{"event", "error"}, {"stage", "installed_package_source"}, {"system", errno}});
                return 1;
            }
        }
        installed.emplace(InstalledComposition{std::move(installed_ports),
                                               std::move(*installed_python), std::move(source)});
    }
    return run_common_resident(std::move(root), std::move(deployment), emit, mode, {},
                               std::move(composition), std::move(installed),
                               enable_tools) == ResidentBootstrapCode::clean
               ? 0
               : 1;
}
#endif

}
