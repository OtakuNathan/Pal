#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "local_resident_text.hpp"
#include "../execution/observation_receipt.hpp"
#include "attachment_file.hpp"
#include "../channel/endpoint_data.hpp"
#include "dialogue.hpp"
#include "dialogue_presentation.hpp"
#include "plugin_confirmation.hpp"
#include "task_event_watch.hpp"
#include "../control/command_lexer.hpp"
#include "../channel/user_route.hpp"
#include "pal_native/static_flow.hpp"
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <array>
#include <cerrno>
#include <sys/stat.h>
#include <map>
#include <set>
#include "pal_native/thread_affinity.hpp"
#include "pal_native/variant_access.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "pal_native/read_range.hpp"
#define SM_DEF "local_resident_text_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap {
struct UserRouteWriteJob {
    uv_loop_t* loop;
    std::string root;
    channel::UserRoute route;
    bool ordinary;
};
struct RouteWriteResult {
    channel::UserRouteReceipt saved;
    background::Pending inbox{};
};
struct UserRouteWriteError {
    int system;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::bootstrap::UserRouteWriteError> {
    static auto make() noexcept {
        return pal::native_v1::bootstrap::UserRouteWriteError{UV_ENOMEM};
    }
};
template <> struct async_submission_failed_error<pal::native_v1::bootstrap::UserRouteWriteError> {
    static auto make(int status) noexcept {
        return pal::native_v1::bootstrap::UserRouteWriteError{status};
    }
};
template <> struct cancel_error<pal::native_v1::bootstrap::UserRouteWriteError> {
    static auto make(cancel_kind) noexcept {
        return pal::native_v1::bootstrap::UserRouteWriteError{UV_ECANCELED};
    }
};
}
namespace pal::native_v1::bootstrap {
namespace {
// Channel jobs carry owned data. Only the loop joins a result.
namespace data = channel::endpoint_data;
struct PreferenceJob {
    uv_loop_t* loop;
    std::string database, name, kind;
    std::variant<ToolPluginAction, channel::AuthChange> operation;
};
data::Owner::Preference execute(PreferenceJob job) noexcept {
    auto stamp = dialogue_timestamp();
    if (!stamp)
        return {{data::Code::unavailable}};
    data::Owner owner;
    auto status = owner.configure(std::exchange(job.database, {}));
    if (!status.ok())
        return {status};
    if (std::holds_alternative<channel::AuthChange>(job.operation))
        return owner.set_auth(std::exchange(job.name, {}), std::exchange(job.kind, {}),
                              transfer::move(stamp).value(),
                              std::get<channel::AuthChange>(std::exchange(job.operation, {})));
    auto action = std::get<ToolPluginAction>(job.operation);
    using A = ToolPluginAction;
    return owner.set_preference(std::exchange(job.name, {}), std::exchange(job.kind, {}),
                                *transfer::move(stamp), action == A::enable || action == A::disable,
                                action == A::enable || action == A::attach);
}
struct AttachmentJob {
    uv_loop_t* loop;
    TaskAttachment file;
};
PreparedAttachment execute(AttachmentJob job) noexcept {
    return attachment_file::prepare(transfer::move(job).file);
}
RouteWriteResult execute(UserRouteWriteJob job) noexcept {
    channel::UserRouteOwner owner(job.root);
    RouteWriteResult result{owner.save(std::exchange(job.route, {}))};
    if (job.ordinary && result.saved.failure.ok()) {
        // A role workspace cannot receive the resident's background results.
        auto marker = job.root + "/role_pack.json";
        struct stat st{};
        if (::lstat(marker.c_str(), &st) != 0) {
            if (errno == ENOENT)
                return {transfer::move(result).saved, background::read(transfer::move(job).root)};
            else
                result.inbox.status.system = errno;
        }
    }
    return result;
}
struct EventReply {
    std::unique_ptr<TaskEventSource> source;
    TaskRead result;
    std::optional<TaskDecision> decision{};
    std::optional<ir::SnapshotRef> capture{};
    std::string refuse{};
};
struct EventJob {
    uv_loop_t* loop;
    std::unique_ptr<TaskEventSource> source;
    std::string claim;
    TaskDisposition disposition = TaskDisposition::refused;
    std::optional<TaskSelection> selection;
    std::string snapshot_root{};
    std::optional<ir::SnapshotRef> discard{};
    std::optional<TaskResponse> received{};
    bool background{};
    EventReply run() noexcept {
        if (selection) {
            auto decision = received ? received->decision.value_or(TaskDecision::uncertain)
                                     : source->select(std::exchange(selection, {}).value());
            return {std::exchange(source, {}), TaskPoll::advanced, decision};
        }
        const bool settling = !claim.empty();
        TaskRead result = received   ? std::exchange(received, {}).value().read
                          : settling ? source->settle(std::exchange(claim, {}), disposition)
                                     : source->take();
        if (settling) {
            auto* poll = std::get_if<TaskPoll>(&result);
            if ((poll && (*poll == TaskPoll::empty || *poll == TaskPoll::retained)) ||
                (!poll && disposition != TaskDisposition::accepted))
                result.emplace<TaskPoll>(TaskPoll::failed);
        }
        if (discard)
            execution::discard_observation(std::exchange(discard, {}).value(), snapshot_root);
        if (snapshot_root.empty() || !std::holds_alternative<TaskNotice>(result))
            return {std::exchange(source, {}), transfer::move(result)};
        auto notice = std::get<TaskNotice>(transfer::move(result));
        auto* content = std::get_if<TaskContent>(&notice.content);
        auto* text = content ? std::get_if<std::string>(content) : nullptr;
        if (!text)
            return {std::exchange(source, {}), transfer::move(notice)};
        auto receipt = execution::prepare_observation(std::exchange(*text, {}), notice.id,
                                                      std::exchange(snapshot_root, {}));
        if (!receipt) {
            // Keep the original with its provider. Never ACK data we failed to save.
            std::fprintf(stderr, "pal-diag {\"event\":\"observation_snapshot_failed\"}\n");
            auto claim = std::exchange(notice.claim, {});
            if (source->asynchronous())
                return {std::exchange(source, {}),
                        transfer::move(notice),
                        {},
                        {},
                        transfer::move(claim)};
            auto refused = source->settle(transfer::move(claim), TaskDisposition::refused);
            return {std::exchange(source, {}), transfer::move(refused)};
        }
        text->assign(std::exchange(receipt->text, {}));
        return {std::exchange(source, {}),
                transfer::move(notice),
                {},
                transfer::move(receipt).value().capture};
    }
};
EventReply execute(EventJob job) noexcept {
    return job.run();
}
template <class Job, class Result>
class ChannelWork final : public flux_foundry::fast_awaitable_base<ChannelWork<Job, Result>, Result,
                                                                   UserRouteWriteError> {
    std::optional<Job> job_;
    std::optional<Result> result_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<ChannelWork*>(request->data);
        self->result_.emplace(execute(std::exchange(self->job_, {}).value()));
        OPENSSL_thread_stop();
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<ChannelWork*>(request->data);
        self->job_.reset();
        if (!status && self->result_)
            self->resume(async_result_type(flux_foundry::value_tag,
                                           std::exchange(self->result_, {}).value()));
        else
            self->resume(async_result_type(flux_foundry::error_tag,
                                           UserRouteWriteError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<Result, UserRouteWriteError>;
    explicit ChannelWork(flux_foundry::result_t<Job, UserRouteWriteError> input) noexcept {
        if (input.has_value())
            job_.emplace(transfer::move(input).value());
    }
    bool available() const noexcept {
        return bool(job_);
    }
    // The plugin owner completes the RPC on its own loop. Return to the
    // channel loop before scheduling any snapshot work in the worker pool.
    int submit() noexcept {
        if constexpr (std::is_same_v<Job, EventJob>) {
            if (job_->source->asynchronous()) {
                struct Completion {
                    uv_async_t ready{};
                    ChannelWork* owner;
                    std::optional<TaskResponse> result;
                    explicit Completion(ChannelWork* channel) : owner(channel) {}
                    void complete(TaskResponse reply) noexcept {
                        result.emplace(transfer::move(reply));
                        if (uv_async_send(&ready))
                            std::terminate();
                    }
                };
                auto ticket = storage::try_owner<Completion>(this);
                int error =
                    ticket && job_->loop
                        ? uv_async_init(
                              job_->loop, &ticket->ready,
                              [](uv_async_t* handle) {
                                  auto* done = static_cast<Completion*>(handle->data);
                                  auto* owner = done->owner;
                                  owner->job_->received.emplace(
                                      std::exchange(done->result, {}).value());
                                  uv_close(interop::uv_handle(handle), [](uv_handle_t* h) {
                                      std::unique_ptr<Completion> retired(
                                          static_cast<Completion*>(uv_handle_get_data(h)));
                                  });
                                  // Complete before the channel check callback. A close callback runs
                                  // afterwards and might be the final event before the loop parks.
                                  if (owner->job_->snapshot_root.empty() ||
                                      (!owner->job_->discard && std::holds_alternative<TaskPoll>(
                                                                    owner->job_->received->read))) {
                                      auto result = execute(std::exchange(owner->job_, {}).value());

                                      owner->resume(async_result_type(flux_foundry::value_tag,
                                                                      transfer::move(result)));
                                  } else
                                      owner->submit_work();
                              })
                        : UV_ENOMEM;
                if (error) {
                    job_.reset();
                    this->resume(
                        async_result_type(flux_foundry::error_tag, UserRouteWriteError{error}));
                    return 0;
                }
                auto* slot = ticket.release();
                slot->ready.data = slot;
                if (!job_->source->begin(TaskQuery{job_->claim, job_->disposition, job_->selection,
                                                   job_->background},
                                         [slot](TaskResponse response) {
                                             slot->complete(transfer::move(response));
                                         }))
                    slot->complete({});
                return 0;
            }
        }
        return submit_work();
    }
    int submit_work() noexcept {
        work_.data = this;
        auto status = job_->loop ? uv_queue_work(job_->loop, &work_, work, joined) : UV_EINVAL;
        if (status) {
            job_.reset();
            this->resume(async_result_type(flux_foundry::error_tag, UserRouteWriteError{status}));
        }
        return 0;
    }
};
using UserRouteWriteAwaitable = ChannelWork<UserRouteWriteJob, RouteWriteResult>;
using EventAwaitable = ChannelWork<EventJob, EventReply>;
using AttachmentAwaitable = ChannelWork<AttachmentJob, PreparedAttachment>;
using PreferenceAwaitable = ChannelWork<PreferenceJob, data::Owner::Preference>;
struct PreferenceReceiver {
    using value_type = PreferenceAwaitable::async_result_type;
    struct Mailbox {
        mutable std::optional<PreferenceDone> done;
        void finish(data::Owner::Preference result) const {
            auto status = result.status;
            auto complete = std::exchange(done, {}).value();
            complete({status.ok(), result.changed, status.extent == data::Extent::unknown,
                      status.system, std::exchange(result.undo, {})});
        }
    };
    lease::access::shared_access<Mailbox const> mailbox;
    void emplace(value_type reply) noexcept {
        if (reply.has_value())
            mailbox->finish(transfer::move(reply).value());
        else
            mailbox->finish(
                {{data::Code::unavailable, reply.error().system, 0, data::Extent::unknown}});
    }
};
struct AttachmentReceiver {
    using value_type = AttachmentAwaitable::async_result_type;
    struct Mailbox {
        mutable std::map<std::uint64_t, AttachmentReady> pending;
        std::uint64_t next = 1;
        AttachmentReady take(std::uint64_t ticket) const {
            auto slot = pending.extract(ticket);
            if (slot.empty())
                std::terminate();
            return std::exchange(slot.mapped(), {});
        }
    };
    lease::access::shared_access<Mailbox const> mailbox;
    std::uint64_t ticket;
    void emplace(value_type reply) noexcept {
        auto done = mailbox->take(ticket);
        if (reply.has_value())
            done(transfer::move(reply).value());
        else
            done(AttachmentFailure::worker);
    }
};
using Json = ir::Json;
std::optional<std::string> session_id() noexcept {
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), bytes.size()) != 1)
        return {};
    std::string result;
    result.reserve(32);
    constexpr char hex[] = "0123456789abcdef";
    for (auto byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}
channel::HumanFrames control_reply(std::string text) {
    return {channel::TextDelta{transfer::move(text)},
            channel::Completed{channel::CompletionKind::control, channel::FinishReason::stop}};
}
channel::HumanFrames error_reply(std::string text) {
    return {channel::PresentationFailure{channel::FailureKind::terminal, transfer::move(text)}};
}
std::string failure_text(DialogueTextDiagnostic const* value) {
    Json fault{{"code", static_cast<int>(value->domain)}, {"kind", static_cast<int>(value->kind)}};
    if (value->domain == DialogueCode::settings_unobserved)
        wire_json::put(&fault, "diagnostic", value->diagnostic);
    if (value->model_kind)
        wire_json::put(&fault, "model_kind", static_cast<int>(*value->model_kind));
    if (value->submission)
        wire_json::put(&fault, "model_extent", static_cast<int>(*value->submission));
    if (value->http_status)
        wire_json::put(&fault, "http_status", *value->http_status);
    if (value->storage) {
        wire_json::put(&fault, "storage_code", static_cast<int>(value->storage->code));
        wire_json::put(&fault, "storage_extent", static_cast<int>(value->storage->extent));
        wire_json::put(&fault, "system", value->storage->system);
    }
    if (value->checkpoint)
        wire_json::put(&fault, "checkpoint_code", static_cast<int>(*value->checkpoint));
    if (value->history)
        wire_json::put(&fault, "history_code", static_cast<int>(*value->history));
    if (value->cut)
        wire_json::put(&fault, "cut_code", static_cast<int>(*value->cut));
    Json record{{"event", "turn_failed"}, {"failure", transfer::move(fault)}};
    if (value->submission)
        wire_json::put(&record, "extent", static_cast<int>(*value->submission));
    return Json::array({transfer::move(record)}).dump();
}
channel::HumanFrames interrupted_reply() {
    return {channel::PresentationFailure{channel::FailureKind::generation, "interrupted"},
            channel::Completed{channel::CompletionKind::generation,
                               channel::FinishReason::interrupted}};
}
channel::HumanFrames answer_reply(std::string text) {
    channel::HumanFrames frames;
    if (!text.empty())
        frames.emplace_back(channel::TextDelta{transfer::move(text)});
    frames.emplace_back(
        channel::Completed{channel::CompletionKind::generation, channel::FinishReason::stop});
    return frames;
}
}
class LocalResidentTextChannel::Impl {
    struct Phase final : jacquard::LocalResidentTextPhase::Machine<Phase> {

        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(Phase::validate_rulebook());
    using E = Phase::Event;
    using S = Phase::State;
    Phase phase_;
    template <E Event> void advance() noexcept {
        if (!phase_.dispatch<Event>())
            std::terminate();
    }
    void stop_admission() noexcept {
        if (phase_.state() == S::Fresh || phase_.state() == S::Serving)
            advance<E::Stop>();
    }
    struct Pending {
        HumanReplyRoute route;
        std::string external, message, binding;
        bool terminal = false;
        std::optional<DialogueTextDiagnostic> diagnostic;
        std::string preview_prefix;
        bool preview_paused = false;
        // Only unadmitted frames may travel with a later physical batch.
        channel::HumanFrames deferred;
        std::size_t deferred_bytes = 0;
        std::set<std::pair<std::string, std::string>> echoed{};
        channel::HumanFrames with_deferred(channel::HumanFrames tail) {
            if (deferred.empty())
                return tail;
            for (auto frame : transfer::Drain{transfer::move(tail)})
                deferred.emplace_back(transfer::move(frame));
            deferred_bytes = 0;
            return std::exchange(deferred, {});
        }
        std::vector<ReviewResponse> proposals;
        struct FailedProposal {
            CompactProposalDraft draft;
            ReviewResponse failure;
        };
        std::vector<FailedProposal> failed_proposals;
        std::optional<channel::UserRoute> cache_route{};
        bool cache_hot_capable = false;
        OpeningContext opening{};
        std::optional<channel::UserRoute> observation_origin{};
    };
    ThreadAffinity owner_{};
    std::unique_ptr<LocalHumanSocket> socket_;
    std::unique_ptr<LocalConfigurationSocket> configuration_;
    std::optional<LocalHubCloseReceipt> human_close_;
    std::optional<bool> configuration_close_;
    std::optional<HumanLoopIngress> ingress_;
    std::string session_, root_;
    struct InterruptClaim {
        HumanReplyRoute route;
        bool ordinary;
    };
    struct QueuedImmediate {
        LocalImmediateRequest request;
        std::optional<InterruptClaim> interrupt;
    };
    using RouteInput = std::variant<LocalSocketMessage, QueuedImmediate>;
    std::optional<RouteInput>
        route_write_; // exact reserved ingress, no model or channel data in worker
    uv_loop_t* loop_ = nullptr;
    std::optional<Pending> pending_;
    struct SideRoute {
        Pending presentation;
        bool immediate;
    };
    std::optional<SideRoute> side_route_;
    struct ControlRoute {
        HumanReplyRoute route;
        std::string external;
    };
    std::optional<ControlRoute> control_route_, configuration_route_;
    std::vector<ControlRoute> compact_waiters_;
    bool configuration_background_copy_ = false;
    std::optional<std::pair<HumanReplyRoute, std::function<void(bool)>>> configuration_notice_;
    // These controls are one registration: publish at start and retire together
    // after draining all immediate routes and their delivery receipts.
    struct ControlPorts {
        LocalCataloguePort catalogue;
        LocalReviewPort review;
        LocalControlResolver classify;
        LocalPanelResolver panel;
        LocalPanelView panel_view;
        LocalHumanBoundary retire_advice;
        LocalStatusPort status;
        LocalSidePort side_port;
        LocalConfigurationPort configuration_port;
        LocalTurnSettlementRender terminal_render;
    } controls_;
    LocalPluginControl plugin_control_;
    PluginConfirmation plugin_confirmation_;
    LocalCacheReminderPort cache_;
    std::optional<channel::HumanFrames> catalogue_stage_;
    // Only published cards can authorize an exact selection. Scope is
    // allocated by the physical owner, not supplied by the peer.
    struct BoundReview {
        std::uint64_t scope;
        ReviewBinding binding;
        std::optional<channel::UserRoute> task_route{};
        std::string_view batch() const {
            return binding.batch;
        }
    };
    std::vector<BoundReview> review_bindings_;
    std::optional<std::pair<channel::UserRoute, HumanReplyRoute>> cache_authority_;
    struct HotPublication {
        channel::UserRoute route;
        HumanReplyRoute scope;
        CacheHotResult result;
        std::function<void(bool)> done;
    };
    std::optional<HotPublication> hot_publication_;
    static constexpr std::size_t review_binding_limit = 64;
    uv_check_t* check_ = nullptr;
    uv_async_t* wake_ = nullptr;
    LocalResidentChannelReport report_;
    std::function<void(LocalResidentChannelReport)> shutdown_done_;
    bool on_owner() const noexcept {
        return owner_.here();
    }
    void wake() noexcept {
        if (wake_) {
            if (auto status = uv_async_send(wake_); status) {
                if (!report_.system)
                    report_.system = status;
            }
        }
    }
    struct NoticeCredit {
        HumanReplyRoute route;
        std::string claim;
    };
    std::optional<NoticeCredit> notice_;
    std::optional<TaskNotice> staging_notice_;
    std::optional<ReviewBinding> staged_review_;
    struct NoticeBinding {
        std::string id;
        channel::UserRoute route;
    };
    std::optional<NoticeBinding> notice_binding_;
    std::unique_ptr<TaskEventSource> events_;
    TaskEventWatch event_watch_;
    bool event_job_ = false;
    bool event_retained_ = true;
    bool event_deferred_ = false;
    std::optional<TaskSelection> task_selection_;
    void event_error(int status) noexcept {
        if (!report_.system)
            report_.system = status;
        stop_admission();
        ingress_->stop();
        wake();
    }
    static void readable_event(uv_poll_t* poll, int status, int) noexcept {
        auto* owner = static_cast<Impl*>(poll->data);
        int rc = uv_poll_stop(poll);
        if (status < 0 || rc)
            return owner->event_error(status < 0 ? status : rc);
        if (owner->phase_.state() == S::Serving)
            owner->event_work();
    }
    void send_notice(TaskNotice notice) noexcept {
        auto sent =
            socket_->task_notice(std::exchange(notice.route, {}), std::exchange(notice.id, {}),
                                 std::get<TaskContent>(std::exchange(notice.content, {})));
        if (sent.accepted()) {
            notice_.emplace(NoticeCredit{sent.route, std::exchange(notice.claim, {})});
            admission(sent);
        } else {
            staged_review_.reset();
            event_work(transfer::move(notice).claim, sent.code == LocalDeliveryCode::cleanup
                                                         ? TaskDisposition::uncertain
                                                         : TaskDisposition::refused);
        }
    }
    void stage_join(ReviewResponse result) noexcept {
        auto pending = std::exchange(staging_notice_, {});
        if (result.ok && result.binding && result.frames.size() == 2 &&
            std::holds_alternative<channel::Completed>(result.frames.back()) &&
            phase_.state() == S::Serving) {
            auto* frame = &result.frames.front();
            if (auto* card = std::get_if<channel::InteractiveCard>(frame);
                card && card->mode == channel::InteractionMode::open) {
                staged_review_.emplace(std::exchange(result.binding, {}).value());
                pending->content.emplace<TaskContent>(
                    TaskCard{TaskCardMode::memory, std::exchange(card->projection, {})});
            } else if (auto* text = std::get_if<channel::TextDelta>(frame);
                       text && result.binding->actions.empty()) {
                // An entirely rejected batch or a completed replay has no buttons.
                pending->content.emplace<TaskContent>(std::exchange(text->text, {}));
            }
            if (std::holds_alternative<TaskContent>(pending->content)) {
                send_notice(transfer::move(pending).value());
                return wake();
            }
        }
        ++report_.proposal_stage_failed;
        event_work(std::exchange(pending->claim, {}), TaskDisposition::refused);
    }
    void stage_notice(TaskNotice notice) noexcept {
        auto proposal = std::get<TaskProposal>(std::exchange(notice.content, {}));
        ReviewRequest request{proposal.batch, {}, true, transfer::move(proposal)};
        staging_notice_.emplace(transfer::move(notice));
        if (!controls_.review || controls_.review(transfer::move(request), staging_notice_->route,
                                                  [this](ReviewResponse result) {
                                                      stage_join(transfer::move(result));
                                                  }) != Enqueue::queued)
            stage_join({});
    }
    void event_join(EventAwaitable::async_result_type result) noexcept {
        event_job_ = false;
        wake();
        if (!result.has_value())
            return event_error(result.error().system);
        auto reply = transfer::move(result).value();
        events_.reset(reply.source.release());
        if (reply.decision && control_route_) {
            auto code = *reply.decision;
            catalogue_reply(
                control_route_->route,
                code == TaskDecision::accepted
                    ? control_reply("Bunshin response recorded.")
                    : error_reply(
                          code == TaskDecision::refused
                              ? "Bunshin request is invalid or no longer active."
                              : "Bunshin response unconfirmed. Check task status before retrying."));
        }
        if (auto* notice = std::get_if<TaskNotice>(&reply.result)) {
            if (notice_binding_ &&
                (notice->id != notice_binding_->id || notice->route != notice_binding_->route))
                return event_error(UV_EPROTO);
            if (phase_.state() != S::Serving)
                return event_work(std::exchange(notice->claim, {}), TaskDisposition::refused);
            if (!notice_binding_)
                notice_binding_.emplace(NoticeBinding{notice->id, notice->route});
            if (std::holds_alternative<TaskObservation>(notice->content)) {
                auto token = notice->claim;
                offer_observation(std::get<TaskNotice>(transfer::move(reply).result));
                if (!observation_ || observation_->task_claim != token)
                    event_work(transfer::move(token), TaskDisposition::refused);
                return;
            }
            if (std::holds_alternative<TaskProposal>(notice->content))
                return stage_notice(std::get<TaskNotice>(transfer::move(reply).result));
            return send_notice(std::get<TaskNotice>(transfer::move(reply).result));
        }
        notice_binding_.reset();
        auto code = std::get<TaskPoll>(reply.result);
        if (code == TaskPoll::failed)
            return event_error(UV_EPROTO);
        if (phase_.state() != S::Serving)
            return;
        if (task_selection_)
            return event_work();
        if (code == TaskPoll::empty || code == TaskPoll::retained || code == TaskPoll::deferred) {
            event_deferred_ = code == TaskPoll::deferred;
            event_retained_ = code != TaskPoll::empty;
            if (int rc = event_watch_.watch())
                event_error(rc);
            return;
        }
        if (code == TaskPoll::advanced)
            return event_work();
        auto status = event_watch_.retry([](uv_timer_t* timer) {
            auto* owner = static_cast<Impl*>(timer->data);
            if (owner->phase_.state() == S::Serving)
                owner->event_work();
        });
        if (status)
            event_error(status);
    }
    struct EventReceiver {
        using value_type = EventAwaitable::async_result_type;
        struct Mailbox {
            mutable std::optional<value_type> reply;
            void post(value_type value) const noexcept {
                reply.emplace(transfer::move(value));
            }
        };
        lease::access::shared_access<Mailbox const> sink;
        void emplace(value_type reply) noexcept {
            sink->post(transfer::move(reply));
        }
    };
    // FF copies receivers. The sole join runs on this loop before the
    // channel check callback, and can only post into its reserved slot.
    EventReceiver::Mailbox event_mailbox_;
    lease::access::shared_access<EventReceiver::Mailbox const> event_mailbox_port_ =
        lease::access::make_ro(std::as_const(event_mailbox_));
    AttachmentReceiver::Mailbox attachments_;
    lease::access::shared_access<AttachmentReceiver::Mailbox const> attachments_port_ =
        lease::access::make_ro(std::as_const(attachments_));
    PreferenceReceiver::Mailbox preference_;
    lease::access::shared_access<PreferenceReceiver::Mailbox const> preference_port_ =
        lease::access::make_ro(std::as_const(preference_));
    // The observation port is independent of task cards and their delivery credits.
    // One outstanding loan bounds work until a round or background opening accepts it.
    TaskEventWatch observation_watch_;
    std::unique_ptr<TaskEventSource> tool_source_;
    std::optional<TaskNotice> tool_notice_;
    std::optional<ir::SnapshotRef> tool_capture_;
    EventReceiver::Mailbox tool_mailbox_;
    lease::access::shared_access<EventReceiver::Mailbox const> tool_mailbox_port_ =
        lease::access::make_ro(std::as_const(tool_mailbox_));
    bool tool_job_ = false;
    static void readable_observation(uv_poll_t* poll, int status, int) noexcept {
        auto* owner = static_cast<Impl*>(poll->data);
        int rc = uv_poll_stop(poll);
        if (status < 0 || rc)
            return owner->event_error(status < 0 ? status : rc);
        if (owner->phase_.state() == S::Serving)
            owner->tool_work();
    }
    void tool_work(std::string claim = {},
                   TaskDisposition disposition = TaskDisposition::refused) noexcept {
        if (tool_job_ || !tool_source_)
            return event_error(UV_EPROTO);
        tool_job_ = true;
        static const auto blueprint =
            flux_foundry::make_blueprint<EventJob, UserRouteWriteError>() |
            ff_static::await_inline<EventAwaitable>() | flux_foundry::end();
        auto runner = flux_foundry::make_runner_view(blueprint, EventReceiver{tool_mailbox_port_});
        if (!runner(EventJob{loop_,
                             std::exchange(tool_source_, {}),
                             transfer::move(claim),
                             disposition,
                             {},
                             root_ + "/data/result-snapshots",
                             disposition == TaskDisposition::refused
                                 ? std::exchange(tool_capture_, {})
                                 : std::nullopt})) {
            tool_job_ = false;
            return event_error(UV_ENOMEM);
        }
        if (tool_mailbox_.reply)
            wake();
    }
    void tool_join(EventAwaitable::async_result_type result) noexcept {
        tool_job_ = false;
        if (!result.has_value())
            return event_error(result.error().system);
        auto reply = transfer::move(result).value();
        tool_source_.reset(reply.source.release());
        if (!reply.refuse.empty())
            return tool_work(std::exchange(reply.refuse, {}), TaskDisposition::refused);
        if (auto* notice = std::get_if<TaskNotice>(&reply.result)) {
            auto* body = std::get_if<TaskContent>(&notice->content);
            if (!body || !std::holds_alternative<std::string>(*body) || tool_notice_)
                return event_error(UV_EPROTO);
            if (reply.capture)
                tool_capture_.emplace(std::exchange(reply.capture, {}).value());
            else
                tool_capture_.reset();
            tool_notice_.emplace(std::get<TaskNotice>(transfer::move(reply).result));
        } else {
            auto code = std::get<TaskPoll>(reply.result);
            if (code != TaskPoll::empty && code != TaskPoll::advanced)
                return event_error(UV_EPROTO);
            if (phase_.state() == S::Serving)
                if (int rc = observation_watch_.watch())
                    return event_error(rc);
        }
        wake();
    }
    void settle_tool(TaskDisposition disposition) noexcept {
        auto notice = std::exchange(tool_notice_, {});
        if (disposition != TaskDisposition::refused)
            tool_capture_.reset();
        tool_work(std::exchange(notice->claim, {}), disposition);
    }
    std::string tool_text() const {
        return std::get<std::string>(std::get<TaskContent>(tool_notice_->content));
    }
    void event_work(std::string claim = {}, TaskDisposition disposition = TaskDisposition::refused,
                    bool background = false) noexcept {
        if (event_job_ || !events_ || notice_ || staging_notice_)
            return event_error(UV_EPROTO);
        event_deferred_ = false;
        event_job_ = true;
        static const auto blueprint =
            flux_foundry::make_blueprint<EventJob, UserRouteWriteError>() |
            ff_static::await_inline<EventAwaitable>() | flux_foundry::end();
        EventReceiver receiver{event_mailbox_port_};
        auto runner = flux_foundry::make_runner_view(blueprint, transfer::move(receiver));
        auto selection = claim.empty() ? std::exchange(task_selection_, {}) : std::nullopt;
        EventJob job{loop_, std::exchange(events_, {}), transfer::move(claim), disposition,
                     transfer::move(selection)};
        job.background = background;
        if (!runner(transfer::move(job)))
            event_join(flux_foundry::error_t<UserRouteWriteError>{UserRouteWriteError{UV_ENOMEM}});
        else if (event_mailbox_.reply)
            wake(); // Synchronous queue refusal needs another loop check.
    }
    void delivery(LocalDeliveryReceipt receipt) noexcept {
        if (notice_ && notice_->route == receipt.route) {
            auto credit = std::exchange(notice_, {});
            if (auto binding = std::exchange(staged_review_, {});
                binding && receipt.code == LocalDeliveryCode::ok)
                publish_binding(credit->route, *transfer::move(binding), true,
                                notice_binding_->route);
            event_work(std::exchange(credit->claim, {}),
                       receipt.code == LocalDeliveryCode::ok ? TaskDisposition::accepted
                       : (receipt.written || receipt.code == LocalDeliveryCode::cleanup)
                           ? TaskDisposition::uncertain
                           : TaskDisposition::refused);
        }
        if (receipt.kind == LocalDeliveryKind::preview || receipt.preview_bytes) {
            // An appended terminal shares one physical batch with its preview.
            // Count the preview's actual byte extent, not a second fake receipt.
            bool joined = receipt.kind == LocalDeliveryKind::preview
                              ? receipt.code == LocalDeliveryCode::ok
                              : receipt.written >= receipt.preview_bytes;
            if (joined)
                ++report_.preview_delivered;
            else
                ++report_.preview_failed;
            if (receipt.kind == LocalDeliveryKind::preview) {
                if (pending_ && receipt.route == pending_->route)
                    flush_tool_messages(&*pending_);
                else if (side_route_ && receipt.route == side_route_->presentation.route)
                    flush_tool_messages(&side_route_->presentation);
            }
        }
        if (receipt.kind == LocalDeliveryKind::terminal) {
            if (receipt.code == LocalDeliveryCode::ok)
                ++report_.delivered;
            else
                ++report_.delivery_failed;
        }
    }
    void admission(LocalDeliveryAdmission observed) noexcept {
        if (observed.kind == LocalDeliveryKind::preview) {
            if (observed.accepted())
                ++report_.preview_accepted;
            else
                ++report_.preview_refused;
        } else if (observed.accepted())
            ++report_.outbox_accepted;
        else
            ++report_.delivery_failed;
    }
    void collect_deliveries() noexcept {
        constexpr unsigned budget = 16;
        for (unsigned i = 0; i < budget; ++i) {
            auto receipt = socket_->take_delivery();
            if (!receipt)
                break;
            delivery(*transfer::move(receipt));
            if (i + 1 == budget)
                wake();
        }
    }
    void configuration_failure() noexcept {
        report_.configuration_failure = true;
        ++report_.configuration_failed;
        if (phase_.state() == S::Serving) {
            stop_admission();
            ingress_->stop();
        }
    }
    void configuration_admission(LocalDeliveryAdmission value) noexcept {
        if (value.accepted())
            ++report_.configuration_accepted;
        else
            configuration_failure();
    }
    void configuration_delivery(LocalDeliveryReceipt value) noexcept {
        if (configuration_notice_ && configuration_notice_->first == value.route) {
            auto notice = std::exchange(configuration_notice_, {});
            notice->second(value.code == LocalDeliveryCode::ok && value.written == value.total);
        }
        if (value.code == LocalDeliveryCode::ok)
            ++report_.configuration_delivered;
        else
            configuration_failure();
    }
    void collect_configuration() noexcept {
        if (!configuration_)
            return;
        constexpr unsigned budget = 16;
        for (unsigned i = 0; i < budget; ++i) {
            auto receipt = configuration_->take_delivery();
            if (!receipt)
                break;
            configuration_delivery(*transfer::move(receipt));
            if (i + 1 == budget)
                wake();
        }
    }
    void configuration_reply(HumanReplyRoute route, Json response,
                             std::function<void(bool)> notice = {}) {
        if (!on_owner() || !configuration_ || !configuration_route_ ||
            configuration_route_->route != route) {
            if (notice)
                notice(false);
            return;
        }
        auto exact = std::exchange(configuration_route_, {});
        configuration_background_copy_ = false;
        auto admitted = configuration_->deliver(route, std::exchange(exact->external, {}),
                                                transfer::move(response));
        if (notice) {
            if (admitted.accepted() && !configuration_notice_)
                configuration_notice_.emplace(route, transfer::move(notice));
            else
                notice(false);
        }
        configuration_admission(transfer::move(admitted));
        wake();
    }
    void pump_configuration() {
        if (!configuration_ || configuration_route_ || phase_.state() != S::Serving)
            return;
        constexpr unsigned budget = 8;
        for (unsigned i = 0; i < budget && phase_.state() == S::Serving && !configuration_route_ &&
                             configuration_->ready();
             ++i) {
            auto input = configuration_->take();
            if (auto* request = std::get_if<LocalConfigurationMessage>(&input)) {
                auto route = request->route;
                configuration_route_.emplace(
                    ControlRoute{route, std::exchange(request->request_id, {})});
                configuration_background_copy_ =
                    request->query == ConfigurationQuery::memory_swap_start ||
                    request->query == ConfigurationQuery::memory_swap_resume;
                auto facts = ingress_->view();
                bool cache_idle = !pending_ && !side_route_ && !control_route_ && facts.serving &&
                                  std::holds_alternative<Idle>(facts.phase) && !facts.pending_users;
                auto admitted = controls_.configuration_port(
                    request->query, std::exchange(request->cache, {}),
                    std::exchange(request->refresh, {}), std::exchange(request->swap, {}),
                    std::exchange(request->provider, {}), cache_idle,
                    [this, route](Json response, std::function<void(bool)> notice) {
                        configuration_reply(route, transfer::move(response),
                                            transfer::move(notice));
                    });
                if (admitted != Enqueue::queued)
                    configuration_reply(
                        route, {{"type", "response"},
                                {"ok", false},
                                {"error",
                                 {{"kind", "sidecar"},
                                  {"message", "Native configuration admission refused"}}}});
            } else if (std::holds_alternative<LocalDeliveryReceipt>(input))
                configuration_delivery(std::get<LocalDeliveryReceipt>(transfer::move(input)));
            else if (std::holds_alternative<LocalDeliveryAdmission>(input))
                configuration_admission(std::get<LocalDeliveryAdmission>(transfer::move(input)));
            else {
                auto code = std::get<LocalSocketError>(input);
                if (code == LocalSocketError::pending)
                    break;
                if (code != LocalSocketError::again) {
                    configuration_failure();
                    break;
                }
            }
            if (i + 1 == budget && configuration_->ready())
                wake();
        }
    }
    std::string identity(HumanReplyRoute route) const {
        return "local-" + session_ + "-" + std::to_string(route.scope) + "-" +
               std::to_string(route.request);
    }
    channel::HumanFrames status() {
        auto facts = ingress_->view();
        return controls_.status({std::holds_alternative<Running>(facts.phase),
                                 std::holds_alternative<Finalizing>(facts.phase),
                                 bool(control_route_),
                                 socket_->buffered_messages() + facts.pending_users,
                                 facts.barriers.contains("memory_maintenance")});
    }
    channel::HumanFrames interrupt(std::optional<InterruptClaim> claim = {}) {
        auto current = ingress_->current();
        bool ordinary = current && pending_ && current->turn_id == pending_->message;
        if (claim && ((claim->ordinary && (!ordinary || pending_->route != claim->route)) ||
                      (!claim->ordinary && (ordinary || !side_route_ ||
                                            side_route_->presentation.route != claim->route))))
            return control_reply("No active turn.");
        if (!ordinary) {
            if (!side_route_)
                return control_reply("No active turn.");
            auto* side = &side_route_->presentation;
            if (!controls_.side_port.interrupt(side->binding, side->message))
                return error_reply("Native side question interrupt refused.");
            side->preview_paused = true;
            return control_reply("Interrupt requested for the current turn.");
        }
        if (ingress_->interrupt(*current) != Enqueue::queued)
            return error_reply("Native interrupt admission refused.");
        pending_->preview_paused = true;
        return control_reply("Interrupt requested for the current turn.");
    }
    void side_reply(HumanReplyRoute route, LocalSideRender render) {
        if (!on_owner() || !socket_ || !side_route_ || side_route_->presentation.route != route)
            return;
        auto exact = std::exchange(side_route_, {});
        auto* value = &exact->presentation;
        collect_deliveries();
        auto frames = value->with_deferred(render(std::exchange(value->preview_prefix, {})));
        if (exact->immediate)
            admission(socket_->deliver_immediate(route, std::exchange(value->external, {}),
                                                 transfer::move(frames)));
        else
            admission(socket_->deliver(route, std::exchange(value->external, {}),
                                       transfer::move(frames)));
        wake();
    }
    void begin_side(LocalSocketMessage value, std::string text, bool immediate) {
        auto route = value.envelope.route;
        auto message = identity(route);
        auto binding = "binding:" + message;
        side_route_.emplace(SideRoute{
            Pending{route, std::exchange(value.request_id, {}), message, binding}, immediate});
        auto admitted = controls_.side_port.begin(
            {transfer::move(binding), transfer::move(message), transfer::move(text),
             transfer::move(value).opening_route},
            [this, route](LocalSideRender render) { side_reply(route, transfer::move(render)); });
        if (admitted != Enqueue::queued)
            side_reply(route, [](std::string) {
                return error_reply("Native side question admission refused.");
            });
    }
    void finish_compact_waiters(channel::HumanFrames frames,
                                std::vector<ReviewBinding> bindings = {}) {
        auto waiters = std::exchange(compact_waiters_, {});
        collect_deliveries();
        for (auto waiter = waiters.begin(); waiter != waiters.end(); ++waiter) {
            auto admitted = socket_->deliver_immediate(waiter->route,
                                                       std::exchange(waiter->external, {}), frames);
            if (!bindings.empty()) {
                for (auto binding : transfer::Drain{std::exchange(bindings, {})})
                    publish_binding(waiter->route, transfer::move(binding), admitted.accepted());
            }
            admission(transfer::move(admitted));
        }
        wake();
    }
    void immediate(LocalImmediateRequest request, std::optional<InterruptClaim> claim) {
        if (request.command == HumanImmediateControl::compact) {
            auto route = request.message.envelope.route;
            if (compact_waiters_.size() >= 32) {
                admission(socket_->deliver_immediate(
                    route, std::exchange(request.message.request_id, {}),
                    error_reply(
                        "Compact queue unavailable. Try again when the current turn ends.")));
                return;
            }
            compact_waiters_.push_back({route, std::exchange(request.message.request_id, {})});
            admission(socket_->present_preview(
                route,
                {channel::TextDelta{"Compact requested. Waiting for the next round boundary.\n"}}));
            return;
        }
        if (request.command == HumanImmediateControl::side_question) {
            auto* plain = std::get_if<std::string>(&request.message.envelope.input);
            auto text = plain ? human_side_question(std::exchange(*plain, {})) : std::nullopt;
            if (text)
                return begin_side(std::exchange(request.message, {}), *transfer::move(text), true);
            admission(socket_->deliver_immediate(request.message.envelope.route,
                                                 std::exchange(request.message.request_id, {}),
                                                 error_reply("Invalid native side question.")));
            return;
        }
        if (request.command == HumanImmediateControl::panel) {
            admission(socket_->deliver_immediate(request.message.envelope.route,
                                                 std::exchange(request.message.request_id, {}),
                                                 controls_.panel_view()));
            return;
        }
        auto frames =
            request.command == HumanImmediateControl::interrupt
                ? (claim ? interrupt(transfer::move(claim)) : control_reply("No active turn."))
                : status();
        admission(socket_->deliver_immediate(request.message.envelope.route,
                                             std::exchange(request.message.request_id, {}),
                                             transfer::move(frames)));
    }
    void publish_binding(HumanReplyRoute route, ReviewBinding binding, bool admitted,
                         std::optional<channel::UserRoute> task_route = {}) {
        // The durable revision remains authoritative; a bounded recent-card
        // table resolves only issued physical selections.
        auto retired = std::ranges::remove(review_bindings_, binding.batch, &BoundReview::batch);
        review_bindings_.erase(retired.begin(), retired.end());
        if (admitted && !binding.actions.empty()) {
            if (review_bindings_.size() == review_binding_limit)
                review_bindings_.erase(review_bindings_.begin());
            review_bindings_.push_back(
                {route.scope, transfer::move(binding), transfer::move(task_route)});
        }
    }
    static ReviewResponse proposal_warning(std::string text) {
        return {{channel::TextDelta{"\n\nMemory proposal publication unconfirmed: " +
                                    transfer::move(text)}},
                {}};
    }
    struct ProposedFrames {
        channel::HumanFrames frames;
        std::vector<ReviewBinding> bindings{};
        void append(std::vector<ReviewResponse> proposals) {
            if (proposals.empty() || frames.empty())
                return;
            auto terminal = std::exchange(frames.back(), {});
            frames.pop_back();
            for (auto response : transfer::Drain{transfer::move(proposals)}) {
                if (response.binding)
                    bindings.push_back(std::exchange(response.binding, {}).value());
                for (auto frame : transfer::Drain{transfer::move(response).frames}) {
                    if (std::holds_alternative<channel::Completed>(frame))
                        continue;
                    if (std::holds_alternative<channel::PresentationFailure>(frame))
                        frames.emplace_back(channel::TextDelta{
                            "\n\nMemory proposal publication unconfirmed: " +
                            std::get<channel::PresentationFailure>(transfer::move(frame))
                                .diagnostic});
                    else
                        frames.push_back(transfer::move(frame));
                }
            }
            frames.push_back(transfer::move(terminal));
        }
    };
    void catalogue_reply(HumanReplyRoute route, channel::HumanFrames frames,
                         std::vector<ReviewResponse> proposals = {}) {
        if (!on_owner() || !socket_ || !control_route_ || control_route_->route != route)
            return;
        auto exact = std::exchange(control_route_, {});
        ProposedFrames publication{transfer::move(frames)};
        publication.append(transfer::move(proposals));
        auto bindings = std::exchange(publication.bindings, {});
        auto combined = transfer::move(publication).frames;
        if (!compact_waiters_.empty() && compact_waiters_.front().route == route) {
            return finish_compact_waiters(transfer::move(combined), transfer::move(bindings));
        }
        auto admitted =
            socket_->deliver(route, std::exchange(exact->external, {}), transfer::move(combined));
        if (!admitted.accepted() && !plugin_confirmation_.discard())
            report_.system = UV_EINVAL;
        for (auto binding : transfer::Drain{transfer::move(bindings)})
            publish_binding(route, transfer::move(binding), admitted.accepted());
        admission(transfer::move(admitted));
        wake();
    }
    void catalogue_result(HumanReplyRoute route, CatalogueResponse response) {
        if (!on_owner() || !socket_ || !control_route_ || control_route_->route != route)
            return;
        if (!response.proposal)
            return catalogue_reply(route, std::exchange(response.frames, {}));
        auto authority = socket_->user_route(route, control_route_->external, session_);
        if (!authority)
            return catalogue_reply(route, std::exchange(response.frames, {}),
                                   {proposal_warning("human route unavailable")});
        catalogue_stage_.emplace(std::exchange(response.frames, {}));
        ReviewRequest work{response.proposal->batch,
                           {},
                           socket_->interaction_capable(route),
                           transfer::move(response).proposal};
        auto admitted = controls_.review(
            transfer::move(work), *transfer::move(authority), [this, route](ReviewResponse staged) {
                if (!catalogue_stage_ || !control_route_ || control_route_->route != route)
                    return;
                auto frames = std::exchange(catalogue_stage_, {});
                if (!staged.ok)
                    ++report_.proposal_stage_failed;
                catalogue_reply(route, *transfer::move(frames), {transfer::move(staged)});
            });
        if (admitted != Enqueue::queued) {
            auto frames = std::exchange(catalogue_stage_, {});
            ++report_.proposal_stage_failed;
            catalogue_reply(route, *transfer::move(frames),
                            {proposal_warning("native staging admission refused")});
        }
    }
    void review_reply(HumanReplyRoute route, ReviewResponse response) {
        if (!on_owner() || !socket_ || !control_route_ || control_route_->route != route)
            return;
        auto exact = std::exchange(control_route_, {});
        auto admitted = socket_->deliver(route, std::exchange(exact->external, {}),
                                         std::exchange(response.frames, {}));
        if (response.binding)
            publish_binding(route, std::exchange(response.binding, {}).value(),
                            admitted.accepted());
        admission(transfer::move(admitted));
        wake();
    }
    void begin_review(ControlRoute value, ReviewRequest request) {
        auto route = value.route;
        auto authority = socket_->user_route(route, value.external, session_);
        if (!controls_.retire_advice(route.scope) || !authority) {
            admission(socket_->deliver(route, std::exchange(value.external, {}),
                                       error_reply("Native memory review route unavailable.")));
            return;
        }
        request.interactive = socket_->interaction_capable(route);
        control_route_.emplace(transfer::move(value));
        auto admitted = controls_.review(
            transfer::move(request), *transfer::move(authority),
            [this, route](ReviewResponse result) { review_reply(route, transfer::move(result)); });
        if (admitted != Enqueue::queued)
            catalogue_reply(route, error_reply("Native memory review admission refused."));
    }
    void begin_catalogue(LocalSocketMessage value, HumanLine line) {
        auto route = value.envelope.route;
        // One exact local route owns the control until terminal settlement.
        control_route_.emplace(ControlRoute{route, transfer::move(value).request_id});
        auto admitted =
            controls_.catalogue(transfer::move(line), [this, route](CatalogueResponse result) {
                catalogue_result(route, transfer::move(result));
            });
        if (admitted != Enqueue::queued)
            catalogue_reply(
                route, error_reply(admitted == Enqueue::invalid
                                       ? "This native text composition does not admit that control."
                                       : "Native catalogue control admission refused."));
    }
    void begin_plugin_control(LocalSocketMessage value, PluginControlInput input,
                              std::string text) {
        auto route = value.envelope.route;
        control_route_.emplace(ControlRoute{route, transfer::move(value).request_id});
        if (!plugin_control_ || !controls_.retire_advice(route.scope))
            return catalogue_reply(route, error_reply("Plugin control unavailable."));
        auto code = plugin_control_(
            transfer::move(input), transfer::move(text), [this, route](PluginControlReply reply) {
                if (!reply.ok)
                    return catalogue_reply(route, error_reply(std::exchange(reply.text, {})));
                if (reply.draft) {
                    auto id = session_id();
                    if (!id ||
                        !plugin_confirmation_.publish(route.scope, *id, uv_hrtime() / 1000000,
                                                      std::exchange(reply.draft, {}).value()))
                        return catalogue_reply(route,
                                               error_reply("Plugin confirmation unavailable."));
                    reply.text +=
                        "\nConfirm within 60 seconds on this connection. Any other message cancels.\n/confirm plugin-" +
                        *id;
                }
                if (reply.text.empty())
                    return catalogue_reply(route,
                                           {channel::Completed{channel::CompletionKind::control,
                                                               channel::FinishReason::stop}});
                catalogue_reply(route, control_reply(transfer::move(reply).text));
            });
        if (code != Enqueue::queued)
            catalogue_reply(route, error_reply("Plugin command admission refused."));
    }
    void control_response(LocalSocketMessage value, channel::HumanFrames frames) {
        auto route = value.envelope.route;
        admission(
            socket_->deliver(route, transfer::move(value).request_id, transfer::move(frames)));
    }
    void dispatch_control(LocalSocketMessage value, HumanControlPlan command) {
        auto route = value.envelope.route;
        if (command.route == HumanControlRoute::side_question) {
            if (controls_.retire_advice(route.scope))
                return begin_side(transfer::move(value), std::exchange(command.text, {}), false);
            return control_response(transfer::move(value),
                                    error_reply("Native human control boundary refused."));
        } else if (command.route == HumanControlRoute::invalid_side_question) {
            (void)controls_.retire_advice(route.scope);
            return control_response(transfer::move(value),
                                    error_reply("Invalid native side question."));
        } else if (command.route == HumanControlRoute::status ||
                   command.route == HumanControlRoute::interrupt ||
                   command.route == HumanControlRoute::quit) {
            if (!controls_.retire_advice(route.scope))
                return control_response(transfer::move(value),
                                        error_reply("Native human control boundary refused."));
            else if (command.route == HumanControlRoute::status)
                return control_response(transfer::move(value), status());
            else if (command.route == HumanControlRoute::interrupt)
                return control_response(transfer::move(value), interrupt());
            else {
                control_response(transfer::move(value), control_reply("Closing native dialogue."));
                stop_admission();
                ingress_->stop();
            }
        } else if (command.route == HumanControlRoute::invalid_review) {
            (void)controls_.retire_advice(route.scope);
            return control_response(transfer::move(value),
                                    error_reply("Usage: /memory_review [batch_id]"));
        } else if (command.route == HumanControlRoute::review_open) {
            return begin_review({route, std::exchange(value.request_id, {})},
                                {std::exchange(command.text, {}), {}});
        } else if (command.route == HumanControlRoute::plugin) {
            if (command.plugin)
                return begin_plugin_control(transfer::move(value),
                                            std::exchange(command.plugin, {}).value(),
                                            std::exchange(command.text, {}));
            return control_response(transfer::move(value),
                                    error_reply("Plugin control unavailable."));
        } else if (command.route == HumanControlRoute::catalogue) {
            return begin_catalogue(transfer::move(value),
                                   HumanLine{transfer::move(command).text,
                                             route.scope,
                                             {},
                                             {socket_->model_confirmation_capable(route),
                                              socket_->reset_confirmation_capable(route),
                                              socket_->model_menu_capable(route),
                                              socket_->control_panel_capable(route)}});
        } else
            return control_response(transfer::move(value),
                                    error_reply("Native human control boundary refused."));
    }
    void select_interaction(LocalSocketMessage value) {
        auto route = value.envelope.route;
        if (value.interaction->kind == HumanInteractionKind::control_panel) {
            auto selection = std::exchange(value.interaction, {}).value();
            if (!controls_.panel || !socket_->control_panel_capable(route) || selection.input) {
                admission(
                    socket_->deliver(route, std::exchange(value.request_id, {}),
                                     error_reply("Native control panel selection is invalid.")));
                return;
            }
            auto selected =
                controls_.panel({std::exchange(selection.id, {}),
                                 std::exchange(selection.token, {}), HumanMenuKind::panel},
                                route.scope);
            if (std::holds_alternative<channel::HumanFrames>(selected)) {
                admission(
                    socket_->deliver(route, std::exchange(value.request_id, {}),
                                     std::get<channel::HumanFrames>(transfer::move(selected))));
                return;
            }
            return dispatch_control(transfer::move(value),
                                    std::get<HumanControlPlan>(transfer::move(selected)));
        }
        if (value.interaction->kind == HumanInteractionKind::model_confirmation) {
            auto selection = std::exchange(value.interaction, {}).value();
            if (!socket_->model_confirmation_capable(route) || selection.input) {
                admission(socket_->deliver(
                    route, std::exchange(value.request_id, {}),
                    error_reply("Native model confirmation selection is invalid.")));
                return;
            }
            return begin_catalogue(transfer::move(value),
                                   HumanLine{"",
                                             route.scope,
                                             HumanModelChoice{std::exchange(selection.id, {}),
                                                              std::exchange(selection.token, {})},
                                             {true, socket_->reset_confirmation_capable(route),
                                              socket_->model_menu_capable(route),
                                              socket_->control_panel_capable(route)}});
        }
        if (value.interaction->kind == HumanInteractionKind::reset_confirmation) {
            auto selection = std::exchange(value.interaction, {}).value();
            if (!socket_->reset_confirmation_capable(route) || selection.input) {
                admission(socket_->deliver(
                    route, std::exchange(value.request_id, {}),
                    error_reply("Native reset confirmation selection is invalid.")));
                return;
            }
            return begin_catalogue(transfer::move(value),
                                   HumanLine{"",
                                             route.scope,
                                             HumanResetChoice{std::exchange(selection.id, {}),
                                                              std::exchange(selection.token, {})},
                                             {socket_->model_confirmation_capable(route), true,
                                              socket_->model_menu_capable(route),
                                              socket_->control_panel_capable(route)}});
        }
        if (value.interaction->kind == HumanInteractionKind::model_menu) {
            auto selection = std::exchange(value.interaction, {}).value();
            if (!socket_->model_menu_capable(route) || selection.input) {
                admission(socket_->deliver(route, std::exchange(value.request_id, {}),
                                           error_reply("Native model menu selection is invalid.")));
                return;
            }
            return begin_catalogue(transfer::move(value),
                                   HumanLine{"",
                                             route.scope,
                                             HumanMenuChoice{std::exchange(selection.id, {}),
                                                             std::exchange(selection.token, {})},
                                             {socket_->model_confirmation_capable(route),
                                              socket_->reset_confirmation_capable(route), true,
                                              socket_->control_panel_capable(route)}});
        }
        if (value.interaction->kind == HumanInteractionKind::cache_notice) {
            auto authority = socket_->user_route(route, value.request_id, session_);
            if (!cache_.select || !socket_->cache_notice_capable(route) || !authority ||
                value.interaction->input) {
                admission(socket_->deliver(
                    route, std::exchange(value.request_id, {}),
                    error_reply("Native cache reminder selection is unavailable.")));
                return;
            }
            control_route_.emplace(ControlRoute{route, std::exchange(value.request_id, {})});
            auto accepted = cache_.select(std::exchange(value.interaction, {}).value(),
                                          *transfer::move(authority), route.scope,
                                          [this, route](CatalogueResponse response) {
                                              catalogue_result(route, transfer::move(response));
                                          });
            if (accepted != Enqueue::queued)
                catalogue_reply(route, error_reply("Native cache reminder selection refused."));
            return;
        }
        if (value.interaction->id.starts_with("task_card_")) {
            auto authority = socket_->user_route(route, value.request_id, session_);
            if (!authority || !socket_->interaction_capable(route) || !event_watch_ ||
                task_selection_) {
                admission(socket_->deliver(route, std::exchange(value.request_id, {}),
                                           error_reply("Task selection unavailable.")));
                return;
            }
            control_route_.emplace(ControlRoute{route, std::exchange(value.request_id, {})});
            auto selection = std::exchange(value.interaction, {}).value();
            task_selection_.emplace(
                TaskSelection{std::exchange(selection.id, {}), std::exchange(selection.token, {}),
                              std::exchange(selection.input, {}), *transfer::move(authority)});
            if (event_job_ || notice_ || staging_notice_ || notice_binding_)
                return;
            if (int rc = event_watch_.pause())
                return event_error(rc);
            return event_work();
        }
        return select_review(transfer::move(value));
    }
    void select_review(LocalSocketMessage value) {
        auto selection = std::exchange(value.interaction, {}).value();
        auto route = value.envelope.route;
        auto found = read_range::first(
            review_bindings_.begin(), review_bindings_.end(),
            [this, id = &selection.id, route, request = &value.request_id](auto const* entry) {
                if (entry->binding.batch != *id)
                    return false;
                if (!entry->task_route)
                    return entry->scope == route.scope;
                // Detached tickets have a different transport scope. Compare authenticated actors.
                auto actual = socket_->user_route(route, *request, session_);
                return actual && entry->task_route->endpoint == actual->endpoint &&
                       entry->task_route->channel == actual->channel &&
                       entry->task_route->scope == actual->scope;
            });
        if (socket_->interaction_capable(route) && found != review_bindings_.end()) {
            auto action = read_range::first(
                found->binding.actions.begin(), found->binding.actions.end(),
                [token = &selection.token](auto const* entry) { return entry->first == *token; });
            if (action != found->binding.actions.end() &&
                action->second.input_required == selection.input.has_value()) {
                auto decision = action->second;
                if (selection.input)
                    decision.input.emplace(std::exchange(selection.input, {}).value());
                else
                    decision.input.reset();
                ReviewRequest request{std::exchange(selection.id, {}), transfer::move(decision)};
                return begin_review({route, std::exchange(value.request_id, {})},
                                    transfer::move(request));
            }
        }
        admission(socket_->deliver(
            route, transfer::move(value).request_id,
            error_reply("interaction is unavailable or the selection is invalid")));
    }
    void offer_ordinary(LocalSocketMessage value, history::HumanBody body) {
        auto route = value.envelope.route;
        if (!controls_.retire_advice(route.scope)) {
            admission(socket_->deliver(route, std::exchange(value.request_id, {}),
                                       error_reply("Native human control boundary refused.")));
            return;
        }
        auto message = identity(route);
        auto binding = "binding:" + message;
        auto cache_route = cache_.settled && socket_->cache_notice_capable(route)
                               ? socket_->user_route(route, value.request_id, session_)
                               : std::nullopt;
        auto origin = value.opening_route;
        pending_.emplace(Pending{
            .route = route,
            .external = std::exchange(value.request_id, {}),
            .message = message,
            .binding = binding,
            .cache_route = transfer::move(cache_route),
            .cache_hot_capable = socket_->cache_hot_result_capable(route),
            .opening = {std::exchange(value.opening_route, {}), std::exchange(value.handoffs, {})},
            .observation_origin = transfer::move(origin)});
        auto offered = ingress_->offer({transfer::move(message),
                                        std::nullopt,
                                        transfer::move(binding),
                                        {},
                                        transfer::move(body)});
        if (offered == Enqueue::queued)
            ++report_.offered;
        else {
            admission(socket_->deliver(route, std::exchange(pending_->external, {}),
                                       error_reply("Native human ingress refused.")));
            pending_.reset();
        }
    }
    void ordinary(LocalSocketMessage value) {
        if (plugin_confirmation_.active()) {
            auto route = value.envelope.route;
            auto* raw = std::get_if<std::string>(&value.envelope.input);
            if (!value.interaction && raw && raw->size() <= 1024 * 1024 && ir::valid_utf8(*raw) &&
                raw->find('\0') == raw->npos && control::slash_candidate(*raw, false)) {
                auto command = control::lex_command(*raw);
                if (command.name == "confirm" && command.arguments.size() == 1 &&
                    command.arguments.front().starts_with("plugin-")) {
                    auto result = plugin_confirmation_.consume(
                        route.scope, command.arguments.front().substr(7), uv_hrtime() / 1000000);
                    if (std::holds_alternative<ConfirmedPluginAction>(result))
                        return begin_plugin_control(
                            transfer::move(value),
                            std::get<ConfirmedPluginAction>(transfer::move(result)), {});
                    admission(
                        socket_->deliver(route, std::exchange(value.request_id, {}),
                                         error_reply("Plugin confirmation expired or invalid.")));
                    return;
                }
            }
            if (!plugin_confirmation_.discard()) {
                admission(socket_->deliver(route, std::exchange(value.request_id, {}),
                                           error_reply("Plugin confirmation retirement failed.")));
                return;
            }
        }
        if (value.interaction)
            return select_interaction(transfer::move(value));
        auto route = value.envelope.route;
        if (auto* body = std::get_if<history::HumanBody>(&value.envelope.input)) {
            if (body->code() == history::HumanBodyCode::invalid) {
                (void)controls_.retire_advice(route.scope);
                admission(socket_->deliver(route, std::exchange(value.request_id, {}),
                                           error_reply("Invalid native human semantic body.")));
                return;
            }
            auto owned = std::get<history::HumanBody>(std::exchange(value.envelope.input, {}));
            return offer_ordinary(transfer::move(value), transfer::move(owned));
        }
        auto text = std::get<std::string>(std::exchange(value.envelope.input, {}));
        if (text.empty()) {
            admission(socket_->deliver(route, std::exchange(value.request_id, {}),
                                       {channel::Completed{channel::CompletionKind::control,
                                                           channel::FinishReason::stop}}));
            return;
        }
        if (text.size() > 1024 * 1024 || !ir::valid_utf8(text) || text.find('\0') != text.npos) {
            (void)controls_.retire_advice(route.scope);
            admission(socket_->deliver(route, std::exchange(value.request_id, {}),
                                       error_reply("Invalid native human text.")));
            return;
        }
        if (control::slash_candidate(text, false))
            return dispatch_control(transfer::move(value),
                                    controls_.classify(transfer::move(text)));
        offer_ordinary(transfer::move(value),
                       history::HumanBody{{history::HumanText{transfer::move(text)}}});
    }
    static LocalSocketMessage* route_message(RouteInput* input) noexcept {
        if (auto* value = std::get_if<LocalSocketMessage>(input))
            return value;
        return &std::get<QueuedImmediate>(*input).request.message;
    }
    void dispatch_route(RouteInput input) {
        if (std::holds_alternative<LocalSocketMessage>(input))
            ordinary(std::get<LocalSocketMessage>(transfer::move(input)));
        else {
            auto exact = std::get<QueuedImmediate>(transfer::move(input));
            immediate(std::exchange(exact.request, {}), std::exchange(exact.interrupt, {}));
        }
    }
    void refuse_route(RouteInput input, std::string reason) {
        bool immediate = std::holds_alternative<QueuedImmediate>(input);
        auto value = immediate ? std::get<QueuedImmediate>(transfer::move(input)).request.message
                               : std::get<LocalSocketMessage>(transfer::move(input));
        auto route = value.envelope.route;
        if (immediate)
            admission(socket_->deliver_immediate(route, std::exchange(value.request_id, {}),
                                                 error_reply(transfer::move(reason))));
        else
            admission(socket_->deliver(route, transfer::move(value).request_id,
                                       error_reply(transfer::move(reason))));
    }
    void route_joined(HumanReplyRoute expected, RouteWriteResult result) {
        if (!on_owner() || !route_write_ ||
            route_message(&*route_write_)->envelope.route != expected)
            std::terminate(); // internal exact receipt invariant
        auto input = std::exchange(route_write_, {});
        auto receipt = std::exchange(result.saved, {});
        auto failure = receipt.failure;
        if (failure.extent == persistence::Extent::committed)
            ++report_.route_committed;
        if (!failure.ok() || receipt.value || failure.extent != persistence::Extent::committed) {
            ++report_.route_write_failed;
            auto reason = "Native user route persistence refused (code=" +
                          std::to_string(static_cast<int>(failure.code)) +
                          ", extent=" + std::to_string(static_cast<int>(failure.extent)) +
                          ", system=" + std::to_string(failure.system) +
                          ", cleanup=" + std::to_string(failure.cleanup) + ").";
            refuse_route(transfer::move(input).value(), transfer::move(reason));
        } else if (phase_.state() != S::Serving)
            refuse_route(transfer::move(input).value(),
                         "Native resident stopped before human admission.");
        else if (!result.inbox.status.ok()) {
            auto status = result.inbox.status;
            refuse_route(transfer::move(input).value(),
                         "Background inbox read failed (sqlite=" + std::to_string(status.sqlite) +
                             ", system=" + std::to_string(status.system) +
                             ", cleanup=" + std::to_string(status.cleanup) + ").");
        } else {
            if (auto* ordinary = std::get_if<LocalSocketMessage>(&*input))
                lease::access::make_rw(ordinary->handoffs)
                    .assign(transfer::move(result).inbox.items);
            dispatch_route(*transfer::move(input));
        }
        wake();
    }
    struct RouteReceiver {
        using value_type = UserRouteWriteAwaitable::async_result_type;
        Impl* owner;
        HumanReplyRoute expected;
        void emplace(value_type result) noexcept {
            if (result.has_value())
                owner->route_joined(expected, transfer::move(result).value());
            else
                owner->route_joined(expected,
                                    {{{persistence::Code::unavailable, result.error().system}}});
        }
    };
    void remember_route(RouteInput input) {
        if (route_write_)
            std::terminate();
        auto* message = route_message(&input);
        // Empty/refused frames have no admitted human activity. Rich semantic
        // bodies do not acquire slash-control authority.
        if (auto* text = std::get_if<std::string>(&message->envelope.input)) {
            if (text->empty() || text->size() > 1024 * 1024 || !ir::valid_utf8(*text) ||
                text->find('\0') != text->npos)
                return dispatch_route(transfer::move(input));
        } else if (std::get<history::HumanBody>(message->envelope.input).code() ==
                   history::HumanBodyCode::invalid)
            return dispatch_route(transfer::move(input));
        if (cache_.activity && !message->interaction)
            cache_.activity();
        auto route = message->envelope.route;
        auto value = socket_->user_route(route, message->request_id, session_, true);
        if (!value)
            return refuse_route(transfer::move(input), "Native human route identity refused.");
        // Copy the exact admitted route before the persistence worker consumes it.
        // An immediate command or later channel activity cannot replace this value.
        message->opening_route.emplace(*value);
        auto* text = std::get_if<std::string>(&message->envelope.input);
        bool ordinary_turn = std::holds_alternative<LocalSocketMessage>(input) &&
                             !message->interaction &&
                             (!text || !control::slash_candidate(*text, false));
        route_write_.emplace(transfer::move(input));
        ++report_.route_writes;
        static const auto blueprint =
            flux_foundry::make_blueprint<UserRouteWriteJob, UserRouteWriteError>() |
            ff_static::await_inline<UserRouteWriteAwaitable>() | flux_foundry::end();
        RouteReceiver receiver{this, route};
        auto runner = flux_foundry::make_runner_view(blueprint, receiver);
        if (!runner(UserRouteWriteJob{loop_, root_, *transfer::move(value), ordinary_turn}))
            receiver.emplace(
                flux_foundry::error_t<UserRouteWriteError>{UserRouteWriteError{UV_ENOMEM}});
    }
    template <class Handle> static void retire_loop_handle(Handle* handle) noexcept {
        handle->data = handle;
        uv_close(interop::uv_handle(handle), [](uv_handle_t* closed) {
            std::unique_ptr<Handle> retired(static_cast<Handle*>(uv_handle_get_data(closed)));
        });
    }
    void finish_shutdown(LocalHubCloseReceipt receipt) noexcept {
        if (receipt.ready)
            human_close_.emplace(transfer::move(receipt));
        if (!human_close_ || (configuration_ && !configuration_close_))
            return;
        // Startup failure with no physical listener still has an explicit
        // drain/join boundary. No publication is fabricated.
        stop_admission();
        if (phase_.state() == S::Draining)
            advance<E::Close>();
        if (phase_.state() == S::Closing)
            advance<E::Joined>();
        if (human_close_->failure && !report_.failure)
            report_.failure.emplace(std::exchange(human_close_->failure, {}).value());
        report_.configuration_closed = !configuration_ || *configuration_close_;
        if (hot_publication_)
            report_.system = UV_EBUSY;
        if (!plugin_confirmation_.discard())
            report_.system = UV_EINVAL;
        report_.cleanup_complete = !report_.failure && !report_.system &&
                                   report_.configuration_closed && !report_.configuration_failure;
        report_.closed = report_.cleanup_complete && !report_.listener_failed;
        socket_.reset();
        configuration_.reset();
        ingress_.reset();
        lease::access::make_rw(controls_).assign(ControlPorts{});
        lease::access::make_rw(plugin_control_).assign(decltype(plugin_control_){});
        catalogue_stage_.reset();
        review_bindings_.clear();
        cache_authority_.reset();
        observation_watch_.close();
        tool_source_.reset();
        event_watch_.close();
        events_.reset();
        if (check_) {
            if (auto status = uv_check_stop(check_); status) {
                report_.system = status;
                report_.cleanup_complete = report_.closed = false;
            }
            retire_loop_handle(std::exchange(check_, nullptr));
        }
        if (wake_) {
            retire_loop_handle(std::exchange(wake_, nullptr));
        }
        if (shutdown_done_) {
            auto done = std::exchange(shutdown_done_, {});
            done(report_);
        }
    }
    void poll_close() noexcept {
        if (configuration_ && !configuration_close_)
            if (auto status = configuration_->poll_close())
                configuration_close_.emplace(*status);
        finish_shutdown(human_close_ ? *human_close_ : socket_->poll_close());
    }
    BackgroundIngress offer_;
    LocalObservationSource source_;
    std::uint64_t sequence_{};
    struct Observation {
        BackgroundInput input;
        ObservationClaim claim;
        std::string binding;
        std::optional<channel::UserRoute> route;
        std::string task_claim{};
    };
    std::optional<Observation> observation_;
    // One reserved decision and one terminal receipt, both delivered on this
    // owner before service shutdown. Never call back into Resident here.
    struct ObservationInbox {
        mutable std::optional<BackgroundAdmitted> admitted;
        mutable std::optional<BackgroundReceipt> terminal;
        ReceiptDelivery post(BackgroundReceipt value) const noexcept {
            if (terminal)
                return ReceiptDelivery::refused;
            if (std::holds_alternative<BackgroundAdmitted>(value)) {
                if (admitted)
                    return ReceiptDelivery::refused;
                admitted.emplace(std::get<BackgroundAdmitted>(transfer::move(value)));
            } else
                terminal.emplace(transfer::move(value));
            return ReceiptDelivery::delivered;
        }
    } inbox_;
    lease::access::shared_access<ObservationInbox const> inbox_port_ =
        lease::access::make_ro(std::as_const(inbox_));
    void join_observation() noexcept {
        if (!inbox_.terminal)
            return;
        if (auto* end = std::get_if<BackgroundEnded>(&*inbox_.terminal)) {
            if (inbox_.admitted && inbox_.admitted->owner.generation == end->owner.generation &&
                end->exit == ExitKind::completed && end->close &&
                end->close->memory == MemoryStatus::closed &&
                end->close->checkpoint == ClosePoint::saved && !end->close->diagnostic)
                ++report_.observation_completed;
            else
                ++report_.observation_failed;
        } else if (std::holds_alternative<BackgroundUnavailable>(
                       std::get<BackgroundRefused>(*inbox_.terminal).reason)) {
            ++report_.observation_failed;
            lease::access::make_rw(offer_).assign(decltype(offer_){});
        }
        if (tool_notice_ && observation_ &&
            observation_->binding == "tool-observation:" + tool_notice_->claim) {
            auto* end = std::get_if<BackgroundEnded>(&*inbox_.terminal);
            const bool saved = end && end->close && end->close->memory == MemoryStatus::closed &&
                               end->close->checkpoint == ClosePoint::saved;
            settle_tool(saved ? TaskDisposition::accepted : TaskDisposition::uncertain);
        }
        if (observation_ && !observation_->task_claim.empty()) {
            auto* end = std::get_if<BackgroundEnded>(&*inbox_.terminal);
            const bool saved = end && inbox_.admitted &&
                               inbox_.admitted->owner.generation == end->owner.generation &&
                               end->close && end->close->memory == MemoryStatus::closed &&
                               end->close->checkpoint == ClosePoint::saved;
            event_work(std::exchange(observation_->task_claim, {}),
                       saved                      ? TaskDisposition::accepted
                       : !inbox_.admitted && !end ? TaskDisposition::refused
                                                  : TaskDisposition::uncertain);
        }
        inbox_.admitted.reset();
        inbox_.terminal.reset();
        observation_.reset();
    }
    ObservationClaim observation_claim(TaskNotice* task) {
        if (task) {
            std::optional<channel::UserRoute> route;
            if (!task->route.scope.empty())
                route.emplace(std::exchange(task->route, {}));
            ObservationOpening opening{
                "task-observation:" + task->id,
                std::get<TaskObservation>(std::exchange(task->content, {})).text,
                transfer::move(route)};
            return [pending = ff_static::pending(transfer::move(opening))]() mutable {
                return pending.steal();
            };
        }
        auto claim = source_();
        if (claim || !tool_notice_)
            return claim;
        return [this]() -> std::optional<ObservationOpening> {
            return ObservationOpening{"tool-observation:" + tool_notice_->claim,
                                      tool_text(),
                                      tool_notice_->route,
                                      {},
                                      tool_capture_};
        };
    }
    void offer_observation(std::optional<TaskNotice> task = {}) noexcept {
        if (!offer_ || !source_ || observation_ || phase_.state() != S::Serving || route_write_ ||
            pending_ || side_route_ || control_route_ || configuration_route_ || socket_->ready() ||
            socket_->buffered_messages() || socket_->output_pending() ||
            (configuration_ && configuration_->ready()))
            return;
        auto view = ingress_->view();
        if (!view.serving || view.quiescing || view.compaction_active || view.control_hold ||
            view.temporary_hold || view.source_scan_pending || view.owner_work_active ||
            view.pending_owner_events ||
            view.admission(TurnKind::background) != Admission::eligible)
            return;
        auto claim = observation_claim(task ? &*task : nullptr);
        if (!claim && event_deferred_) {
            if (int rc = event_watch_.pause())
                return event_error(rc);
            return event_work({}, TaskDisposition::refused, true);
        }
        if (!claim)
            return;
        if (!++sequence_) {
            ++report_.observation_failed;
            lease::access::make_rw(offer_).assign(decltype(offer_){});
            return;
        }
        BackgroundInput input{"observation-" + session_ + "-" + std::to_string(sequence_),
                              sequence_};
        observation_.emplace(Observation{input,
                                         transfer::move(claim),
                                         {},
                                         {},
                                         task ? std::exchange(task->claim, {}) : std::string{}});
        auto result = offer_(
            {transfer::move(input), ::pal::native_v1::ReceiptSink<BackgroundReceipt>{
                                        [box = inbox_port_](BackgroundReceipt value) noexcept {
                                            return box->post(transfer::move(value));
                                        }}});
        if (result != Enqueue::queued) {
            observation_.reset();
            if (result != Enqueue::full) {
                ++report_.observation_failed;
                lease::access::make_rw(offer_).assign(decltype(offer_){});
            }
        }
    }
    void pump() noexcept {
        if (!on_owner() || !socket_)
            return;
        if (phase_.state() == S::Closing)
            return poll_close();
        join_observation();
        if (!socket_->poll_provider_change())
            return;
        if (auto reply = std::exchange(tool_mailbox_.reply, {}))
            tool_join(*transfer::move(reply));
        if (tool_notice_ && !offer_ && !observation_)
            settle_tool(TaskDisposition::refused);
        if (auto reply = std::exchange(event_mailbox_.reply, {}))
            event_join(*transfer::move(reply));
        constexpr unsigned budget = 16;
        collect_deliveries();
        collect_configuration();
        if (cache_.pump) {
            bool demand = socket_->ready() || socket_->buffered_messages() ||
                          (configuration_ && configuration_->ready());
            cache_.pump(phase_.state() == S::Serving && !route_write_ && !pending_ &&
                            !control_route_ && !side_route_ && !configuration_route_ && !demand,
                        demand);
        }
        if (!socket_)
            return;
        if (phase_.state() == S::Draining) {
            if (!compact_waiters_.empty() && !control_route_ && !pending_)
                finish_compact_waiters(
                    error_reply("Resident stopped before compact could complete."));
            if (tool_job_ || (observation_ && (tool_notice_ || !observation_->task_claim.empty())))
                return;
            if (tool_notice_ && !observation_)
                return settle_tool(TaskDisposition::refused);
            if (event_job_ || preference_.done || !attachments_.pending.empty() || notice_ ||
                staging_notice_ || route_write_ || pending_ || control_route_ || side_route_ ||
                configuration_route_ || socket_->output_pending() ||
                (configuration_ && configuration_->output_pending()))
                return;
            advance<E::Close>();
            if (configuration_)
                configuration_->begin_close();
            auto human = socket_->begin_close();
            if (configuration_)
                if (auto status = configuration_->poll_close())
                    configuration_close_.emplace(*status);
            finish_shutdown(transfer::move(human));
            return;
        }
        if (phase_.state() != S::Serving || route_write_ ||
            (cache_.observing && cache_.observing()) || (cache_.stopping && cache_.stopping()))
            return;
        pump_configuration();
        if (phase_.state() != S::Serving)
            return;
        if (pending_ || control_route_ || side_route_) {
            auto current = ingress_->current();
            bool main = pending_ && current && current->turn_id == pending_->message &&
                        std::holds_alternative<Running>(ingress_->view().phase);
            // A finalizing ordinary turn retains its route but no longer
            // accepts interruption. Do not redirect its queued stop to a
            // side question until the ordinary settlement has retired.
            if (auto request = socket_->take_immediate(
                    main || (!pending_ && side_route_), main && !side_route_ && !control_route_,
                    [this](std::string text) {
                        auto plan = controls_.classify(transfer::move(text));
                        if (plan.compact)
                            return std::optional{HumanImmediateControl::compact};
                        if (plan.public_panel && controls_.panel_view)
                            return std::optional{HumanImmediateControl::panel};
                        return immediate_control(plan.route);
                    })) {
                // A control may share the conversation but never an active request.
                auto route = request->message.envelope.route;
                if ((pending_ && pending_->route == route) ||
                    (side_route_ && side_route_->presentation.route == route) ||
                    (control_route_ && control_route_->route == route)) {
                    report_.system = UV_EPROTO;
                    stop_admission();
                    ingress_->stop();
                    return;
                }
                std::optional<InterruptClaim> claim;
                if (request->command == HumanImmediateControl::interrupt) {
                    if (main)
                        claim.emplace(InterruptClaim{pending_->route, true});
                    else if (!pending_ && side_route_)
                        claim.emplace(InterruptClaim{side_route_->presentation.route, false});
                }
                remember_route(
                    RouteInput(QueuedImmediate{*transfer::move(request), transfer::move(claim)}));
            }
            return;
        }
        // A dialogue settlement can precede the common program's final
        // receipt by one owner tick. Do not start an idle control in that gap.
        auto facts = ingress_->view();
        if ((configuration_route_ && !configuration_background_copy_) || !facts.serving ||
            !std::holds_alternative<Idle>(facts.phase) || facts.pending_users ||
            (facts.control_hold && facts.control_hold->kind == ControlWorkKind::memory_maintenance))
            return;
        // The final answer or interruption may close the turn without a
        // next preflight. Consume the same request at the idle boundary.
        if (!compact_waiters_.empty()) {
            auto route = compact_waiters_.front().route;
            control_route_.emplace(compact_waiters_.front());
            auto result = controls_.catalogue(HumanLine{"/compact", route.scope, {}, {}},
                                              [this, route](CatalogueResponse value) {
                                                  catalogue_result(route, transfer::move(value));
                                              });
            if (result != Enqueue::queued)
                catalogue_reply(route,
                                error_reply("Compact could not start after the turn closed."));
            return;
        }
        for (unsigned i = 0; i < budget && phase_.state() == S::Serving && !route_write_ &&
                             !pending_ && !control_route_ && !side_route_ && socket_->ready();
             ++i) {
            auto item = socket_->take();
            if (std::holds_alternative<LocalSocketMessage>(item))
                remember_route(RouteInput(std::get<LocalSocketMessage>(transfer::move(item))));
            else if (std::holds_alternative<LocalDeliveryReceipt>(item))
                delivery(std::get<LocalDeliveryReceipt>(transfer::move(item)));
            else if (std::holds_alternative<LocalDeliveryAdmission>(item))
                admission(std::get<LocalDeliveryAdmission>(transfer::move(item)));
            else {
                auto code = std::get<LocalSocketError>(item);
                if (code == LocalSocketError::pending)
                    break;
                if (code != LocalSocketError::again) {
                    if (code == LocalSocketError::listener_failed)
                        report_.listener_failed = true;
                    stop_admission();
                    ingress_->stop();
                    break;
                }
            }
            if (i + 1 == budget && socket_->ready())
                wake();
        }
        offer_observation();
    }

  public:
    void wake_observations() noexcept {
        wake();
    }
    void bind_observations(BackgroundIngress offer, LocalObservationSource source) {
        lease::access::make_rw(offer_).assign(transfer::move(offer));
        lease::access::make_rw(source_).assign(transfer::move(source));
        wake();
    }
    std::optional<ObservationOpening> take_observation(BackgroundInput input) noexcept {
        if (!on_owner() || !observation_ || !observation_->claim || !inbox_.admitted ||
            inbox_.terminal || inbox_.admitted->owner.turn_id != input.turn_id ||
            input.reference != observation_->input.reference ||
            input.turn_id != observation_->input.turn_id)
            return {};
        auto claim = std::exchange(observation_->claim, {});
        auto opening = claim();
        if (opening) {
            observation_->binding.assign(opening->binding);
            if (opening->route)
                observation_->route.emplace(*opening->route);
            else
                observation_->route.reset();
            lease::access::make_rw(opening->destinations).assign(task_destinations());
        }
        return opening;
    }
    bool attachment_turn(std::string turn) const {
        return on_owner() && socket_ && phase_.state() == S::Serving && pending_ &&
               !pending_->terminal && !turn.empty() && pending_->message == turn;
    }
    void prepare_attachment(std::string turn, TaskAttachment file, AttachmentReady done) {
        if (!attachment_turn(transfer::move(turn)))
            return done(AttachmentFailure::inactive);
        static const auto blueprint =
            flux_foundry::make_blueprint<AttachmentJob, UserRouteWriteError>() |
            ff_static::await_inline<AttachmentAwaitable>() | flux_foundry::end();
        if (!attachments_.next)
            return done(AttachmentFailure::worker);
        auto ticket = attachments_.next++;
        attachments_.pending.emplace(ticket, transfer::move(done));
        auto runner = flux_foundry::make_runner_view(blueprint,
                                                     AttachmentReceiver{attachments_port_, ticket});
        if (!runner(AttachmentJob{loop_, transfer::move(file)}))
            attachments_.take(ticket)(AttachmentFailure::worker);
    }
    LocalDeliveryCode send_attachment(std::string turn, std::string id, TaskAttachment file) {
        if (!attachment_turn(transfer::move(turn)))
            return LocalDeliveryCode::wrong_route;
        auto route = socket_->user_route(pending_->route, pending_->external, session_);
        if (!route)
            return LocalDeliveryCode::wrong_route;
        collect_deliveries();
        auto sent = route->channel == "socket"
                        ? socket_->present_attachment(pending_->route, transfer::move(file))
                        : socket_->task_notice(*transfer::move(route), transfer::move(id),
                                               TaskContent{transfer::move(file)});
        admission(sent);
        return sent.code;
    }
    channel::MessageAdmission send_message(channel::ActiveMessage msg) {
        using A = channel::MessageAdmission;
        if (!on_owner() || !socket_ || phase_.state() != S::Serving)
            return A::unavailable;
        auto view = socket_->channel_inventory(msg.endpoint);
        if (view.code != channel::HubCode::ok)
            return A::unavailable;
        if (view.rows.empty())
            return A::missing;
        if (view.rows.size() != 1 || !view.rows.front().attached)
            return A::unavailable;
        if (!view.rows.front().accepts)
            return A::disabled;
        if (view.rows.front().kind == "websocket_bridge" && pending_ &&
            pending_->message == msg.turn && socket_->endpoint(pending_->route) == msg.endpoint)
            return A::peer_reply;
        auto destinations = socket_->task_destinations(true);
        for (auto route = destinations.routes.begin(); route != destinations.routes.end();
             ++route) {
            if (route->endpoint != msg.endpoint || route->channel != view.rows.front().kind)
                continue;
            if (route->channel == "null")
                return A::accepted;
            if (route->scope.empty())
                return A::unsupported;
            auto id = std::exchange(msg.id, {});
            auto sent = socket_->task_notice(std::exchange(*route, {}), transfer::move(id),
                                             TaskContent{transfer::move(msg).text});
            admission(sent);
            switch (sent.code) {
            case LocalDeliveryCode::ok:
                return A::accepted;
            case LocalDeliveryCode::wrong_route:
                return A::unsupported;
            case LocalDeliveryCode::busy:
                return A::busy;
            case LocalDeliveryCode::invalid_frame:
            case LocalDeliveryCode::frame_limit:
                return A::invalid;
            default:
                return A::uncertain;
            }
        }
        return A::unavailable;
    }
    channel::HubObservation channel_inventory(std::string detail) const {
        if (!on_owner() || !socket_)
            return {channel::HubCode::unavailable};
        return socket_->channel_inventory(transfer::move(detail));
    }
    channel::TaskDestinations task_destinations() const noexcept {
        return socket_ ? socket_->task_destinations(true) : channel::TaskDestinations{};
    }
    void bind_plugin_control(LocalPluginControl port) {
        lease::access::make_rw(plugin_control_).assign(transfer::move(port));
    }
    std::string auth_fields(std::string name) const {
        if (!on_owner() || !socket_ || preference_.done || report_.system)
            return {};
        return socket_->auth_fields(transfer::move(name));
    }
    void save_endpoint(std::string name, std::string kind,
                       std::variant<ToolPluginAction, channel::AuthChange> action,
                       PreferenceDone done) {
        if (!on_owner() || preference_.done ||
            (std::holds_alternative<ToolPluginAction>(action) &&
             std::get<ToolPluginAction>(action) == ToolPluginAction::reload))
            return done({false, false, false, UV_EBUSY});
        preference_.done.emplace(transfer::move(done));
        static const auto blueprint =
            flux_foundry::make_blueprint<PreferenceJob, UserRouteWriteError>() |
            ff_static::await_inline<PreferenceAwaitable>() | flux_foundry::end();
        auto runner =
            flux_foundry::make_runner_view(blueprint, PreferenceReceiver{preference_port_});
        if (!runner(PreferenceJob{loop_, root_ + "/pal.sqlite3", transfer::move(name),
                                  transfer::move(kind), transfer::move(action)}))
            preference_.finish({{data::Code::unavailable, UV_ENOMEM}});
    }
    void change_endpoint(std::string name, ToolPluginAction action, PluginChangeDone finish) {
        if (!on_owner() || !socket_ || phase_.state() != S::Serving || preference_.done ||
            report_.system || event_job_ || notice_ || staging_notice_ || task_selection_ ||
            notice_binding_)
            return finish({false, false, false, false, 0,
                           "Channel transition unavailable while delivery is pending"});
        socket_->change_endpoint(transfer::move(name), action, transfer::move(finish));
        wake();
    }
    void change_provider(std::string id, ToolPluginAction action, PluginChangeDone finish) {
        if (!on_owner() || !socket_ || phase_.state() != S::Serving || preference_.done ||
            report_.system || event_job_ || notice_ || staging_notice_ || task_selection_ ||
            notice_binding_)
            return finish({false, false, false, true, 0,
                           "Channel transition unavailable while delivery is pending"});
        socket_->change_provider(transfer::move(id), action, transfer::move(finish));
        wake();
    }
    bool refresh_menu(channel::CommandMenu menu) noexcept {
        return on_owner() && socket_ && socket_->refresh_menu(transfer::move(menu));
    }
    int bind_tool_observations(std::unique_ptr<TaskEventSource> source) noexcept {
        if (!source || !on_owner() || phase_.state() != S::Serving || tool_source_)
            return UV_EINVAL;
        if (int rc =
                observation_watch_.attach(loop_, source->descriptor(), this, readable_observation))
            return rc;
        lease::access::make_rw(tool_source_).assign(transfer::move(source));
        return 0;
    }
    int change_events(std::unique_ptr<TaskEventSource> source) noexcept {
        if (!on_owner() || phase_.state() != S::Serving || report_.system)
            return UV_ECANCELED;
        if (source) {
            if (int rc = event_watch_.attach(loop_, source->descriptor(), this, readable_event))
                return rc;
            event_retained_ = true;
            lease::access::make_rw(events_).assign(transfer::move(source));
        } else {
            if (!events_ || event_retained_ || event_job_ || notice_ || staging_notice_ ||
                task_selection_ || notice_binding_)
                return UV_EBUSY;
            if (int rc = event_watch_.withdraw())
                return rc;
            events_.reset();
        }
        return 0;
    }
    bool start(uv_loop_t* loop, std::string root, channel::ConfiguredChannelPlan configured,
               channel::HubDirectoryAccess directory, HumanLoopIngress ingress,
               LocalCataloguePort catalogue, LocalReviewPort review, LocalControlResolver classify,
               LocalHumanBoundary retire_advice, LocalStatusPort status, LocalSidePort side_port,
               LocalConfigurationPort configuration_port, LocalTurnSettlementRender terminal_render,
               ExternalChannelFactory factory, LocalCacheReminderPort cache,
               LocalPanelResolver panel, LocalPanelView view) noexcept {
        if (!on_owner() || phase_.state() != S::Fresh || socket_ || !ingress.offer ||
            !ingress.current || !ingress.interrupt || !ingress.view || !ingress.stop ||
            !catalogue || !review || !classify || !retire_advice || !status || !side_port.begin ||
            !side_port.interrupt || !configuration_port || !terminal_render) {
            report_.system = UV_EINVAL;
            return false;
        }
        auto session = session_id();
        if (!session) {
            report_.system = UV_EIO;
            return false;
        }
        session_.assign(*transfer::move(session));
        loop_ = loop;
        root_.assign(root);
        ingress_.emplace(transfer::move(ingress));
        lease::access::make_rw(controls_).assign(ControlPorts{
            transfer::move(catalogue), transfer::move(review), transfer::move(classify),
            transfer::move(panel), transfer::move(view), transfer::move(retire_advice),
            transfer::move(status), transfer::move(side_port), transfer::move(configuration_port),
            transfer::move(terminal_render)});
        lease::access::make_rw(cache_).assign(transfer::move(cache));
        auto async = storage::try_owner<uv_async_t>();
        auto check = storage::try_owner<uv_check_t>();
        if (!async || !check) {
            report_.system = UV_ENOMEM;
            return false;
        }
        if (auto status = uv_async_init(loop, async.get(),
                                        [](uv_async_t* h) { static_cast<Impl*>(h->data)->pump(); });
            status) {
            report_.system = status;
            return false;
        }
        wake_ = async.release();
        wake_->data = this;
        if (auto status = uv_check_init(loop, check.get()); status) {
            report_.system = status;
            finish_shutdown({true, {}});
            return false;
        }
        check_ = check.release();
        check_->data = this;
        if (auto status =
                uv_check_start(check_, [](uv_check_t* h) { static_cast<Impl*>(h->data)->pump(); });
            status) {
            report_.system = status;
            finish_shutdown({true, {}});
            return false;
        }
        lease::access::make_rw(socket_).assign(
            std::make_unique<LocalHumanSocket>(loop, transfer::move(directory)));
        if (!socket_->close_wakeup([this] { wake(); }))
            return false;
        if (auto failure = socket_->start_provider_group(root, transfer::move(configured),
                                                         transfer::move(factory))) {
            report_.failure.emplace(transfer::move(failure).value());
            return false;
        }
        lease::access::make_rw(configuration_)
            .assign(std::make_unique<LocalConfigurationSocket>(loop));
        configuration_->close_wakeup([this] { wake(); });
        if (!configuration_->start(transfer::move(root))) {
            report_.configuration_failure = true;
            return false;
        }
        advance<E::Start>();
        return true;
    }
    OpeningContext take_opening_context(std::string_view binding,
                                        std::string_view message) noexcept {
        if (!on_owner() || !pending_ || pending_->terminal || pending_->binding != binding ||
            pending_->message != message)
            return {};
        auto opening = std::exchange(pending_->opening, {});
        if (opening.route && socket_)
            lease::access::make_rw(opening.destinations).assign(socket_->task_destinations(true));
        return opening;
    }
    bool compact_pending(std::string_view binding, std::string_view message) const noexcept {
        return on_owner() && pending_ && pending_->binding == binding &&
               pending_->message == message && !compact_waiters_.empty();
    }
    void compact_settled(std::string_view binding, std::string_view message,
                         DialogueCompactReport report) noexcept {
        if (!compact_pending(binding, message))
            return;
        using namespace presentation;
        std::vector<DisplayEvent> events;
        auto shown = present(
            [events = &events](DisplayKind kind, Json event) {
                events->push_back({kind, transfer::move(event)});
                return true;
            },
            HumanReply{transfer::move(report)});
        finish_compact_waiters(human_frames(transfer::move(events), shown, {}));
    }
    void interject(std::string_view binding, std::string_view message,
                   InterjectionAccess port) noexcept {
        if (!on_owner() || !socket_ || phase_.state() != S::Serving || !pending_ ||
            pending_->terminal || pending_->binding != binding || pending_->message != message ||
            route_write_ || side_route_ || control_route_)
            return;
        collect_deliveries();
        if (tool_notice_ && pending_->observation_origin) {
            const auto* route = &*pending_->observation_origin;
            const auto* source = &tool_notice_->route;
            if (route->endpoint == source->endpoint && route->channel == source->channel &&
                route->scope == source->scope && route->reply_target == source->reply_target) {
                if (port->observe(tool_text(), tool_capture_))
                    settle_tool(TaskDisposition::accepted);
            }
        }
        for (auto receipt : socket_->interject(pending_->route, transfer::move(port)))
            admission(receipt);
    }
    Pending* presentation_target(DialogueTextDelivery const* value) {
        return pending_ && pending_->message == value->message &&
                       pending_->binding == value->binding
                   ? &*pending_
               : side_route_ && side_route_->presentation.message == value->message &&
                       side_route_->presentation.binding == value->binding
                   ? &side_route_->presentation
                   : nullptr;
    }
    void flush_tool_messages(Pending* turn) {
        if (turn->terminal || turn->deferred.empty())
            return;
        auto admitted = socket_->present_preview(turn->route, turn->deferred);
        admission(admitted);
        if (admitted.accepted()) {
            turn->deferred.clear();
            turn->deferred_bytes = 0;
        }
    }
    bool finish_tool_message(DialogueTextDelivery value) noexcept {
        if (!on_owner() || !socket_)
            return false;
        collect_deliveries();
        auto* target = presentation_target(&value);
        if (!target || target->terminal)
            return false;
        auto* turn = &*target;
        // A confirmed tool round ends one public message. Its streamed prefix
        // belongs to this round alone, even if the next response is identical.
        if (!value.text.starts_with(turn->preview_prefix))
            return false;
        value.text.erase(0, turn->preview_prefix.size());
        constexpr std::size_t limit = 16 * 1024 * 1024;
        if (value.text.size() > limit - turn->deferred_bytes)
            return false;
        turn->deferred_bytes += value.text.size();
        if (!value.text.empty())
            turn->deferred.emplace_back(channel::TextDelta{std::exchange(value.text, {})});
        turn->deferred.emplace_back(channel::MessageEnd{});
        turn->preview_prefix.clear();
        turn->preview_paused = false;
        flush_tool_messages(turn);
        return true;
    }
    bool tool_activity(std::string_view binding, std::string_view message) const noexcept {
        return on_owner() && socket_ && pending_ && !pending_->terminal &&
               pending_->binding == binding && pending_->message == message &&
               socket_->tool_activity(pending_->route);
    }
    void tool_echo(std::string_view binding, std::string_view message,
                   channel::ToolEcho echo) noexcept {
        auto refuse = [this](const char* reason, unsigned code) {
            ++report_.echo_refused;
            std::fprintf(
                stderr, "pal-diag {\"event\":\"tool_echo_refused\",\"stage\":\"%s\",\"code\":%u}\n",
                reason, code);
        };
        if (!on_owner() || !socket_ || !pending_ || pending_->terminal ||
            pending_->binding != binding || pending_->message != message)
            return refuse("route", 0);
        if (echo.code != channel::EchoCode::ready)
            return refuse("projection", static_cast<unsigned>(echo.code));
        auto* seen = &pending_->echoed;
        std::optional<std::pair<std::string, std::string>> key;
        if (!echo.dedupe.empty()) {
            key.emplace(echo.tag, std::exchange(echo.dedupe, {}));
            if (seen->contains(*key) || seen->size() >= 256) {
                if (seen->contains(*key))
                    ++report_.echo_duplicates;
                else
                    refuse("dedupe_capacity", 0);
                if (echo.activity.is_null())
                    return;
                // Suppress the repeated card, but settle this distinct workspace row.
                key.reset();
                echo.tag.clear();
                wire_json::replace(&echo.payload, nullptr);
            }
        }
        // The current batch's submissions precede the next round's first
        // content on this lane. No render or network join at the round fence.
        collect_deliveries();
        auto sent = socket_->post_echo(pending_->route, transfer::move(echo));
        if (!sent)
            return;
        if (!sent->accepted())
            return refuse("admission", static_cast<unsigned>(sent->code));
        // Only a local stream write consumes a physical preview credit.
        if (sent->total)
            admission(*sent);
        if (key)
            seen->insert(*transfer::move(key));
        ++report_.echo_accepted;
    }
    void preview(DialogueTextDelivery value) noexcept {
        if (!on_owner() || !socket_ || value.text.empty())
            return;
        auto* target = presentation_target(&value);
        if (!target || target->terminal || target->preview_paused || !target->deferred.empty())
            return;
        constexpr std::size_t limit = 16 * 1024 * 1024;
        if (value.text.size() > limit - target->preview_prefix.size()) {
            target->preview_paused = true;
            ++report_.preview_refused;
            return;
        }
        collect_deliveries();
        auto admitted = socket_->present_delta(target->route, value.text);
        admission(admitted);
        if (admitted.accepted())
            target->preview_prefix += value.text;
        else
            target->preview_paused = true;
    }
    void record_stage(CompactProposalDraft proposal, ReviewResponse response) {
        if (!pending_)
            return;
        if (response.ok)
            pending_->proposals.push_back(transfer::move(response));
        else {
            ++report_.proposal_stage_failed;
            pending_->failed_proposals.push_back(
                {transfer::move(proposal), transfer::move(response)});
        }
    }
    Enqueue stage_compact_proposal(std::string binding, std::string message,
                                   CompactProposalDraft proposal,
                                   std::function<void()> done) noexcept {
        if (!on_owner() || !socket_ || !done || !pending_ || pending_->terminal ||
            pending_->binding != binding || pending_->message != message)
            return Enqueue::invalid;
        auto route = pending_->route;
        auto authority = socket_->user_route(route, pending_->external, session_);
        if (!authority) {
            record_stage(transfer::move(proposal), proposal_warning("human route unavailable"));
            return Enqueue::invalid;
        }
        ReviewRequest work{proposal.batch, {}, socket_->interaction_capable(route), proposal};
        auto admitted =
            controls_.review(transfer::move(work), *transfer::move(authority),
                             [this, route, staged_draft = ff_static::pending(proposal),
                              done = transfer::move(done)](ReviewResponse staged) mutable {
                                 auto proposal = staged_draft.steal();
                                 if (pending_ && pending_->route == route)
                                     record_stage(transfer::move(proposal), transfer::move(staged));
                                 done();
                             });
        if (admitted != Enqueue::queued)
            record_stage(transfer::move(proposal),
                         proposal_warning("native staging admission refused"));
        return admitted;
    }
    void retry_next_proposal(HumanReplyRoute route, std::function<void()> done) {
        // At most one retry per failed draft, in order, using its original
        // stable identity and exact physical human route. No provider submit.
        while (pending_ && pending_->route == route && !pending_->failed_proposals.empty()) {
            auto failed = std::exchange(pending_->failed_proposals.front(), {});
            pending_->failed_proposals.erase(pending_->failed_proposals.begin());
            ++report_.proposal_stage_retried;
            auto authority = socket_->user_route(route, pending_->external, session_);
            if (authority) {
                ReviewRequest work{failed.draft.batch,
                                   {},
                                   socket_->interaction_capable(route),
                                   std::exchange(failed.draft, {})};
                auto admitted =
                    controls_.review(transfer::move(work), *transfer::move(authority),
                                     [this, route, continuation = ff_static::pending(done)](
                                         ReviewResponse staged) mutable {
                                         auto done = continuation.steal();
                                         if (pending_ && pending_->route == route) {
                                             if (!staged.ok)
                                                 ++report_.proposal_stage_failed;
                                             pending_->proposals.push_back(transfer::move(staged));
                                         }
                                         retry_next_proposal(route, transfer::move(done));
                                     });
                if (admitted == Enqueue::queued)
                    return;
            }
            ++report_.proposal_stage_failed;
            pending_->proposals.push_back(transfer::move(failed).failure);
        }
        done();
    }
    Enqueue retry_compact_proposals(std::string binding, std::string message,
                                    std::function<void()> done) noexcept {
        if (!on_owner() || !socket_ || !done || !pending_ || pending_->terminal ||
            pending_->binding != binding || pending_->message != message ||
            pending_->failed_proposals.empty())
            return Enqueue::invalid;
        retry_next_proposal(pending_->route, transfer::move(done));
        return Enqueue::queued;
    }
    Reply::Result enqueue(DialogueTextDelivery value) noexcept {
        if (on_owner() && socket_ && observation_ && !observation_->route &&
            !observation_->task_claim.empty() && value.message == observation_->input.turn_id &&
            value.binding == observation_->binding)
            return OutboxAccepted{std::exchange(value.binding, {})};
        if (on_owner() && socket_ && observation_ && observation_->route &&
            value.message == observation_->input.turn_id &&
            value.binding == observation_->binding) {
            auto route = std::exchange(observation_->route, {});
            auto sent =
                socket_->task_notice(*transfer::move(route), std::exchange(value.message, {}),
                                     TaskContent{std::exchange(value.text, {})});
            if (!observation_->task_claim.empty() && sent.code == LocalDeliveryCode::wrong_route) {
                std::fprintf(stderr, "pal-diag {\"event\":\"task_observation_route_expired\"}\n");
                return OutboxAccepted{std::exchange(value.binding, {})};
            }
            admission(sent);
            if (!sent.accepted())
                return DeliveryRejected{"native observation outbox refused reply"};
            return OutboxAccepted{std::exchange(value.binding, {})};
        }
        if (!on_owner() || !socket_ || !pending_ || pending_->terminal ||
            pending_->message != value.message || pending_->binding != value.binding)
            return DeliveryRejected{"native text reply route is stale"};
        pending_->terminal = true;
        collect_deliveries();
        if (!value.text.starts_with(pending_->preview_prefix)) {
            admission(socket_->deliver(pending_->route, std::exchange(pending_->external, {}),
                                       error_reply("Native presentation prefix mismatch.")));
            return DeliveryRejected{"native presentation prefix mismatch"};
        }
        value.text.erase(0, pending_->preview_prefix.size());
        auto frames = pending_->with_deferred(answer_reply(std::exchange(value.text, {})));
        ProposedFrames publication{transfer::move(frames)};
        publication.append(std::exchange(pending_->proposals, {}));
        auto bindings = std::exchange(publication.bindings, {});
        auto combined = transfer::move(publication).frames;
        auto observed = socket_->deliver(pending_->route, std::exchange(pending_->external, {}),
                                         transfer::move(combined));
        for (auto binding = bindings.begin(); binding != bindings.end(); ++binding)
            publish_binding(pending_->route, std::exchange(*binding, {}), observed.accepted());
        admission(observed);
        if (!observed.accepted())
            return DeliveryRejected{"native local outbox refused reply"};
        return OutboxAccepted{transfer::move(value).binding};
    }
    void diagnose(DialogueTextDiagnostic value) noexcept {
        if (on_owner() && pending_)
            pending_->diagnostic.emplace(transfer::move(value));
    }
    channel::HumanFrames render_settlement(DialogueTextSettlement* value) {
        if (value->terminal)
            return controls_.terminal_render(std::exchange(value->terminal, {}).value(),
                                             std::exchange(pending_->preview_prefix, {}));
        else {
            auto description = pending_->diagnostic ? failure_text(&*pending_->diagnostic)
                               : value->diagnostic
                                   ? value->diagnostic->diagnostic
                                   : "Native human request did not produce a reply.";
            return value->kind == ExitKind::interrupted && value->memory == MemoryStatus::closed
                       ? interrupted_reply()
                       : error_reply(transfer::move(description));
        }
    }
    void settled(DialogueTextSettlement value) noexcept {
        if (!on_owner() || !pending_ || value.binding != pending_->binding ||
            value.message != pending_->message)
            return;
        if (!pending_->terminal) {
            collect_deliveries();
            auto frames = pending_->with_deferred(render_settlement(&value));
            for (auto failed = pending_->failed_proposals.begin();
                 failed != pending_->failed_proposals.end(); ++failed)
                pending_->proposals.push_back(std::exchange(failed->failure, {}));
            pending_->failed_proposals.clear();
            ProposedFrames publication{transfer::move(frames)};
            publication.append(std::exchange(pending_->proposals, {}));
            auto bindings = std::exchange(publication.bindings, {});
            auto combined = transfer::move(publication).frames;
            auto admitted = socket_->deliver(pending_->route, std::exchange(pending_->external, {}),
                                             transfer::move(combined));
            for (auto binding : transfer::Drain{transfer::move(bindings)})
                publish_binding(pending_->route, transfer::move(binding), admitted.accepted());
            admission(transfer::move(admitted));
        }
        auto cache_route = std::exchange(pending_->cache_route, {});
        auto scope = pending_->route;
        auto hot_capable = pending_->cache_hot_capable;
        pending_.reset();
        if (cache_route && cache_.settled && value.kind == ExitKind::completed &&
            value.memory == MemoryStatus::closed && value.checkpoint == ClosePoint::saved) {
            cache_authority_.emplace(*cache_route, scope);
            cache_.settled(transfer::move(cache_route).value(), transfer::move(value).message,
                           hot_capable);
        }
        wake();
    }
    bool maintenance_notice(channel::UserRoute route, std::function<void(bool)> done) noexcept {
        if (!on_owner() || !socket_ || !done)
            return false;
        return socket_->maintenance_notice(transfer::move(route),
                                           [done = transfer::move(done)](LocalDeliveryCode code) {
                                               done(code == LocalDeliveryCode::ok);
                                           }) == LocalDeliveryCode::ok;
    }
    CacheNoticeSubmission cache_notice(channel::UserRoute route, CacheNoticeProjection value,
                                       std::function<void(bool)> done) noexcept {
        if (!on_owner() || !socket_ || !done)
            return CacheNoticeSubmission::absent;
        auto code = socket_->cache_notice(transfer::move(route), transfer::move(value),
                                          [done = transfer::move(done)](LocalDeliveryCode code) {
                                              done(code == LocalDeliveryCode::ok);
                                          });
        if (code == LocalDeliveryCode::ok)
            return CacheNoticeSubmission::accepted;
        if (code == LocalDeliveryCode::io || code == LocalDeliveryCode::timeout ||
            code == LocalDeliveryCode::cleanup)
            return CacheNoticeSubmission::unconfirmed;
        return CacheNoticeSubmission::absent;
    }
    CacheNoticeSubmission publish_hot_result(HotPublication publication,
                                             std::optional<ReviewResponse> staged = {}) {
        std::optional<ReviewBinding> binding;
        if (staged) {
            bool valid = staged->ok && staged->binding && !staged->binding->batch.empty() &&
                         staged->frames.size() == 2 &&
                         std::holds_alternative<channel::Completed>(staged->frames.back());
            auto* card =
                valid ? std::get_if<channel::InteractiveCard>(&staged->frames.front()) : nullptr;
            if (card && card->mode == channel::InteractionMode::open) {
                publication.result.proposal.emplace(std::exchange(card->projection, {}));
                binding.emplace(std::exchange(staged->binding, {}).value());
            } else {
                ++report_.proposal_stage_failed;
                publication.result.proposal_unconfirmed = true;
            }
        }
        const bool stage_failed = publication.result.proposal_unconfirmed;
        auto code = socket_->cache_notice(
            std::exchange(publication.route, {}), std::exchange(publication.result, {}),
            [this, scope = publication.scope, binding = transfer::move(binding), stage_failed,
             done = std::exchange(publication.done, {})](LocalDeliveryCode result) mutable {
                if (binding)
                    publish_binding(scope, std::exchange(*binding, {}),
                                    result == LocalDeliveryCode::ok);
                done(result == LocalDeliveryCode::ok && !stage_failed);
                wake();
            });
        if (code == LocalDeliveryCode::ok)
            return CacheNoticeSubmission::accepted;
        if (code == LocalDeliveryCode::io || code == LocalDeliveryCode::timeout ||
            code == LocalDeliveryCode::cleanup)
            return CacheNoticeSubmission::unconfirmed;
        return CacheNoticeSubmission::absent;
    }
    CacheNoticeSubmission cache_hot_result(channel::UserRoute route, CacheHotResult value,
                                           std::optional<CompactProposalDraft> proposal,
                                           std::function<void(bool)> done) noexcept {
        if (!on_owner() || !socket_ || !done || hot_publication_ || !cache_authority_ ||
            cache_authority_->first != route)
            return CacheNoticeSubmission::absent;
        HotPublication publication{route, cache_authority_->second, transfer::move(value),
                                   transfer::move(done)};
        if (!proposal)
            return publish_hot_result(transfer::move(publication));
        if (publication.result.outcome != CacheHotOutcome::compacted)
            return CacheNoticeSubmission::absent;
        hot_publication_.emplace(transfer::move(publication));
        ReviewRequest request{proposal->batch, {}, true, transfer::move(proposal)};
        auto admitted = controls_.review(
            transfer::move(request), transfer::move(route), [this](ReviewResponse staged) {
                auto pending = std::exchange(hot_publication_, {});
                if (!pending)
                    return;
                // The caller already owns an admitted publication. A local refusal
                // after stage join must complete the same physical receipt.
                auto done = pending->done;
                if (publish_hot_result(*transfer::move(pending), transfer::move(staged)) !=
                    CacheNoticeSubmission::accepted) {
                    done(false);
                    wake();
                }
            });
        if (admitted == Enqueue::queued)
            return CacheNoticeSubmission::accepted;
        auto pending = std::exchange(hot_publication_, {});
        if (!pending)
            return CacheNoticeSubmission::unconfirmed;
        pending->result.proposal_unconfirmed = true;
        ++report_.proposal_stage_failed;
        return publish_hot_result(*transfer::move(pending));
    }
    void quiesce() noexcept {
        if (on_owner())
            stop_admission();
    }
    void begin_shutdown(std::function<void(LocalResidentChannelReport)> done) noexcept {
        if (!on_owner())
            return;
        stop_admission();
        if (!socket_) {
            if (phase_.state() != S::Closed) {
                lease::access::make_rw(shutdown_done_).assign(transfer::move(done));
                finish_shutdown({true, {}});
            } else if (done)
                done(report_);
            return;
        }
        lease::access::make_rw(shutdown_done_).assign(transfer::move(done));
        // The Resident has joined its exact program before this call.
        join_observation();
        if (observation_ && !report_.system)
            report_.system = UV_EBUSY;
        // A residual route is not a successful reply.
        if (pending_) {
            if (!pending_->terminal) {
                collect_deliveries();
                admission(socket_->deliver(
                    pending_->route, std::exchange(pending_->external, {}),
                    error_reply("Native resident stopped with unresolved reply.")));
            }
            pending_.reset();
        }
        if (side_route_) {
            auto route = side_route_->presentation.route;
            side_reply(route, [](std::string) {
                return error_reply("Native resident stopped with unresolved side question.");
            });
            if (!report_.system)
                report_.system = UV_EBUSY;
        }
        if (control_route_) {
            auto route = std::exchange(control_route_, {});
            admission(socket_->deliver(
                route->route, std::exchange(route->external, {}),
                error_reply("Native resident stopped with unresolved catalogue control.")));
            if (!report_.system)
                report_.system = UV_EBUSY;
        }
        pump();
    }
    LocalResidentChannelReport report() const {
        return report_;
    }
};
void LocalResidentTextChannel::wake_observations() const noexcept {
    impl_->wake_observations();
}
int LocalResidentTextChannel::bind_tool_observations(
    std::unique_ptr<TaskEventSource> source) const noexcept {
    return impl_->bind_tool_observations(transfer::move(source));
}
void LocalResidentTextChannel::bind_observations(BackgroundIngress offer,
                                                 LocalObservationSource source) const {
    impl_->bind_observations(transfer::move(offer), transfer::move(source));
}
std::optional<ObservationOpening>
LocalResidentTextChannel::take_observation(BackgroundInput input) noexcept {
    return impl_->take_observation(transfer::move(input));
}
LocalResidentTextChannel::LocalResidentTextChannel() : impl_(std::make_unique<Impl>()) {}
LocalResidentTextChannel::~LocalResidentTextChannel() = default;
bool LocalResidentTextChannel::start(
    uv_loop_s* loop, std::string root, channel::ConfiguredChannelPlan configured,
    channel::HubDirectoryAccess directory, HumanLoopIngress ingress, LocalCataloguePort catalogue,
    LocalReviewPort review, LocalControlResolver classify, LocalHumanBoundary retire_advice,
    LocalStatusPort status, LocalSidePort side_port, LocalConfigurationPort configuration_port,
    LocalTurnSettlementRender terminal_render, ExternalChannelFactory factory,
    LocalCacheReminderPort cache, LocalPanelResolver panel, LocalPanelView view) const noexcept {
    return loop &&
           impl_->start(&*loop, transfer::move(root), transfer::move(configured),
                        transfer::move(directory), transfer::move(ingress),
                        transfer::move(catalogue), transfer::move(review), transfer::move(classify),
                        transfer::move(retire_advice), transfer::move(status),
                        transfer::move(side_port), transfer::move(configuration_port),
                        transfer::move(terminal_render), transfer::move(factory),
                        transfer::move(cache), transfer::move(panel), transfer::move(view));
}
void LocalResidentTextChannel::prepare_attachment(std::string turn, TaskAttachment file,
                                                  AttachmentReady done) const {
    impl_->prepare_attachment(transfer::move(turn), transfer::move(file), transfer::move(done));
}
LocalDeliveryCode LocalResidentTextChannel::send_attachment(std::string turn, std::string id,
                                                            TaskAttachment file) const {
    return impl_->send_attachment(transfer::move(turn), transfer::move(id), transfer::move(file));
}
channel::MessageAdmission LocalResidentTextChannel::send_message(channel::ActiveMessage msg) const {
    return impl_->send_message(transfer::move(msg));
}
channel::HubObservation LocalResidentTextChannel::channel_inventory(std::string detail) const {
    return impl_->channel_inventory(transfer::move(detail));
}
channel::TaskDestinations LocalResidentTextChannel::task_destinations() const noexcept {
    return impl_->task_destinations();
}
void LocalResidentTextChannel::bind_plugin_control(LocalPluginControl port) const {
    impl_->bind_plugin_control(transfer::move(port));
}
void LocalResidentTextChannel::change_endpoint(std::string name, ToolPluginAction action,
                                               PluginChangeDone finish) const {
    impl_->change_endpoint(transfer::move(name), action, transfer::move(finish));
}
std::string LocalResidentTextChannel::auth_fields(std::string name) const {
    return impl_->auth_fields(transfer::move(name));
}
void LocalResidentTextChannel::save_auth(std::string name, std::string kind,
                                         channel::AuthChange change, PreferenceDone done) const {
    impl_->save_endpoint(transfer::move(name), transfer::move(kind), transfer::move(change),
                         transfer::move(done));
}
void LocalResidentTextChannel::save_endpoint(std::string name, std::string kind,
                                             ToolPluginAction action, PreferenceDone done) const {
    impl_->save_endpoint(transfer::move(name), transfer::move(kind), action, transfer::move(done));
}
void LocalResidentTextChannel::change_provider(std::string id, ToolPluginAction action,
                                               PluginChangeDone finish) const {
    impl_->change_provider(transfer::move(id), action, transfer::move(finish));
}
bool LocalResidentTextChannel::refresh_menu(channel::CommandMenu menu) const noexcept {
    return impl_->refresh_menu(transfer::move(menu));
}
int LocalResidentTextChannel::change_events(
    std::unique_ptr<TaskEventSource> source) const noexcept {
    return impl_->change_events(transfer::move(source));
}
Reply::Result LocalResidentTextChannel::enqueue(DialogueTextDelivery value) noexcept {
    return impl_->enqueue(transfer::move(value));
}
OpeningContext LocalResidentTextChannel::take_opening_context(std::string_view binding,
                                                              std::string_view message) noexcept {
    return impl_->take_opening_context(binding, message);
}
bool LocalResidentTextChannel::compact_pending(std::string_view binding,
                                               std::string_view message) const noexcept {
    return impl_->compact_pending(binding, message);
}
void LocalResidentTextChannel::compact_settled(std::string_view binding, std::string_view message,
                                               DialogueCompactReport report) noexcept {
    impl_->compact_settled(binding, message, transfer::move(report));
}
void LocalResidentTextChannel::interject(std::string_view binding, std::string_view message,
                                         InterjectionAccess port) noexcept {
    impl_->interject(binding, message, transfer::move(port));
}
bool LocalResidentTextChannel::finish_tool_message(DialogueTextDelivery value) noexcept {
    return impl_->finish_tool_message(transfer::move(value));
}
bool LocalResidentTextChannel::tool_activity(std::string_view binding,
                                             std::string_view message) const noexcept {
    return impl_->tool_activity(binding, message);
}
void LocalResidentTextChannel::tool_echo(std::string_view binding, std::string_view message,
                                         channel::ToolEcho echo) noexcept {
    impl_->tool_echo(binding, message, transfer::move(echo));
}
void LocalResidentTextChannel::preview(DialogueTextDelivery value) noexcept {
    impl_->preview(transfer::move(value));
}
void LocalResidentTextChannel::diagnose(DialogueTextDiagnostic value) noexcept {
    impl_->diagnose(transfer::move(value));
}
void LocalResidentTextChannel::settled(DialogueTextSettlement value) noexcept {
    impl_->settled(transfer::move(value));
}
Enqueue LocalResidentTextChannel::stage_compact_proposal(std::string binding, std::string message,
                                                         CompactProposalDraft proposal,
                                                         std::function<void()> done) noexcept {
    return impl_->stage_compact_proposal(transfer::move(binding), transfer::move(message),
                                         transfer::move(proposal), transfer::move(done));
}
Enqueue LocalResidentTextChannel::retry_compact_proposals(std::string binding, std::string message,
                                                          std::function<void()> done) noexcept {
    return impl_->retry_compact_proposals(transfer::move(binding), transfer::move(message),
                                          transfer::move(done));
}
bool LocalResidentTextChannel::maintenance_notice(channel::UserRoute route,
                                                  std::function<void(bool)> done) noexcept {
    return impl_->maintenance_notice(transfer::move(route), transfer::move(done));
}
CacheNoticeSubmission
LocalResidentTextChannel::cache_notice(channel::UserRoute route, CacheNoticeProjection value,
                                       std::function<void(bool)> done) noexcept {
    return impl_->cache_notice(transfer::move(route), transfer::move(value), transfer::move(done));
}
CacheNoticeSubmission
LocalResidentTextChannel::cache_hot_result(channel::UserRoute route, CacheHotResult value,
                                           std::optional<CompactProposalDraft> proposal,
                                           std::function<void(bool)> done) noexcept {
    return impl_->cache_hot_result(transfer::move(route), transfer::move(value),
                                   transfer::move(proposal), transfer::move(done));
}
void LocalResidentTextChannel::quiesce() noexcept {
    impl_->quiesce();
}
void LocalResidentTextChannel::begin_shutdown(
    std::function<void(LocalResidentChannelReport)> done) noexcept {
    impl_->begin_shutdown(transfer::move(done));
}
LocalResidentChannelReport LocalResidentTextChannel::report() const {
    return impl_->report();
}
}
