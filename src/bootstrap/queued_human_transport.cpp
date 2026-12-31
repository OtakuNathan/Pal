#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include <span>
#include "pal_native/variant_access.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "queued_human_transport.hpp"
#include "dialogue_ingress.hpp"
#include "../control/command_lexer.hpp"
#include <deque>
#include <map>
#include <limits>
#include <new>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <cerrno>
#include <cstdio>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error The native queued transport must be exception disabled
#endif

namespace pal::native_v1::bootstrap {
namespace {
constexpr std::size_t limit = 64, field_limit = 64 * 1024;
constexpr std::size_t extent_limit = 16 * 1024 * 1024;
// Allow for queueing, multipart delivery and provider-owned network timeouts.
// This watchdog bounds the wait for a missing physical receipt from admission.
constexpr std::uint64_t receipt_timeout_ms = 5 * 60 * 1000;
bool field(std::string_view value) noexcept { return !value.empty() && value.size() <= field_limit && value.find('\0') == value.npos; }
std::optional<std::size_t> extent(std::span<channel::HumanFrame const> frames) noexcept {
  if(frames.empty() || frames.size() > limit) return {};
  std::size_t count = 0;
  for(auto frame = frames.begin(); frame != frames.end(); ++frame) {
    auto size = transfer::inspect(&*frame, [](auto const* part) -> std::size_t {
      using T = std::remove_cvref_t<decltype(*part)>;
      if constexpr(std::is_same_v<T, channel::TextDelta>) return part->text.size();
      else if constexpr(std::is_same_v<T, channel::ControlText>) {
        // Only the human projection is transferred to the physical
        // queue. Bound the detached diagnostic independently.
        if(part->diagnostic.size() >= extent_limit) return extent_limit;
        return part->human.size();
      } else if constexpr(std::is_same_v<T, channel::PresentationFailure>) {
        if(part->diagnostic.size() >= extent_limit) return extent_limit;
        return part->human.empty() ? part->diagnostic.size() : part->human.size();
      } else if constexpr(std::is_same_v<T, channel::InteractiveCard>) return part->projection.size();
      else return 0;
    });
    if(size >= extent_limit || count > extent_limit - (size + 1)) return {};
    count += size + 1; // logical UTF-8 payload plus one frame marker
  }
  return count;
}
class QueuedTransport final {
  struct Active {
    HumanReplyRoute route;
    std::string request, actor;
    std::uint64_t token;
    bool terminal = false, preview = false;
  };
  struct Credit {
    std::uint64_t ticket;
    HumanReplyRoute route;
    std::size_t extent;
    LocalDeliveryKind kind;
    std::uint64_t deadline;
    MaintenanceNoticeDone notice{};
    bool task = false;
    std::optional<QueuedHumanReceipt> completed{};
    // Only a definitive refusal before submission is eligible for dispatch.
    std::optional<QueuedHumanPresentation> unsubmitted{};
  };
  uv_loop_s* loop_;
  channel::ExternalChannelDeclaration declaration_;
  std::uint64_t prefix_, next_scope_ = 1, next_request_ = 1, next_ticket_ = 1, last_route_token_ = 0;
  port::Owner<HumanQueuePort> port_;
  std::deque<QueuedHumanInput> input_;
  std::map<std::uint64_t, Active> active_;
  std::deque<Credit> pending_;
  std::optional<channel::UserRoute> observed_;
  bool hot_result_admitted_ = false;
  struct CacheRoute {
    channel::UserRoute route;
    // Consuming the choices transfers presentation cleanup to the channel.
    std::optional<std::array<std::string, 3>> choices;
  };
  std::map<std::string, CacheRoute, std::less<>> cache_routes_;
  bool cache_pending() const noexcept {
    for(auto it = cache_routes_.cbegin(); it != cache_routes_.cend(); ++it)
      if(it->second.choices) return true;
    return false;
  }
  void admitted_selection(QueuedHumanInput const* message) noexcept {
    if(!message->interaction || message->interaction->kind != HumanInteractionKind::cache_notice) return;
    auto const* choice = &*message->interaction;
    auto found = cache_routes_.find(choice->id);
    if(found == cache_routes_.end()) return;
    auto* card = &found->second;
    if(!card->choices || card->route.scope != declaration_.endpoint + ":" + message->actor ||
       std::ranges::find(*card->choices, choice->token) == card->choices->end())
      return;
    // Retain the original route only for the reminder owner's exact retirement.
    // The ordinary reply route and the domain's one-shot permit are independent.
    card->choices.reset();
  }
  std::deque<LocalDeliveryReceipt> receipts_;
  uv_poll_t poll_{};
  uv_timer_t deadline_{};
  unsigned handles_to_join_ = 0;
  bool deadline_initialized_ = false;
  int fd_ = -1;
  bool opened_ = false, poll_initialized_ = false, closing_ = false, joined_ = false, failure_ = false, clean_ = true;
  std::optional<std::function<void()>> wake_;
  void notify() noexcept {
    if(wake_) (*wake_)();
  }
  void fail_notices(LocalDeliveryCode code) noexcept {
    for(auto credit = pending_.begin(); credit != pending_.end(); ++credit) {
      if(std::exchange(credit->task, false)) receipts_.push_back({LocalDeliveryCode::cleanup, credit->route, 0, credit->extent, 0, 0, credit->kind});
      if(auto done = std::exchange(credit->notice, {})) done(code);
    }
  }
  bool listener_error_reported_ = false;
  LocalSocketError report_failure() const noexcept { return listener_error_reported_ ? LocalSocketError::pending : LocalSocketError::receipt_failed; }
  void fault(char const* reason, int code) noexcept {
    if(code) stdio::line(stderr, {"native queue fault reason=", reason, " code=", std::to_string(code)});
    receipt_failure(reason);
  }
  void fault(char const* reason) noexcept { receipt_failure(reason); }

  // Return one outcome per admitted credit. A lost ACK cannot establish
  // refusal, so pending effects remain uncertain. Keep already known results.
  void receipt_failure(char const* reason) noexcept {
    if(failure_) return;
    stdio::line(stderr,
                {"native channel receipt failure provider=", declaration_.provider.c_str(), " kind=", declaration_.kind.c_str(), " reason=", reason,
                 " pending=", std::to_string(pending_.size()), " buffered=", std::to_string(input_.size()), " active=", std::to_string(active_.size())});
    failure_ = true;
    if(poll_initialized_ && uv_poll_stop(&poll_)) clean_ = false;
    if(deadline_initialized_ && uv_timer_stop(&deadline_)) clean_ = false;
    port_->isolate(&input_);
    input_.clear();
    cache_routes_.clear();
    active_.clear();
    while(!pending_.empty()) {
      auto credit = std::exchange(pending_.front(), {});
      pending_.pop_front();
      if(credit.notice) credit.notice(LocalDeliveryCode::cleanup);
      else {
        auto result =
            credit.completed.value_or(QueuedHumanReceipt{credit.ticket, credit.unsubmitted ? LocalDeliveryCode::busy : LocalDeliveryCode::cleanup, 0});
        receipts_.push_back({result.code, credit.route, result.written, credit.extent, 0, 0, credit.kind});
      }
    }
    notify();
  }
  bool deferred() const noexcept { return !pending_.empty() && pending_.back().unsubmitted.has_value(); }
  void flush_deferred() noexcept {
    if(!deferred()) return;
    uv_update_time(loop_);
    for(auto it = pending_.begin(); it != pending_.end(); ++it) {
      if(!it->unsubmitted) continue;
      if(it->deadline <= uv_now(loop_)) return receipt_failure("submission_deadline");
      auto code = port_->submit(*it->unsubmitted);
      if(code == LocalDeliveryCode::busy) return;
      if(code != LocalDeliveryCode::ok) return fault("terminal_submit", static_cast<int>(code));
      it->unsubmitted.reset();
    }
  }
  void arm_deadline() noexcept {
    if(!deadline_initialized_ || closing_ || failure_) return;
    if(pending_.empty()) {
      if(uv_timer_stop(&deadline_)) fault("timer_stop");
      return;
    }
    uv_update_time(loop_);
    auto now = uv_now(loop_);
    auto left = pending_.front().deadline > now ? pending_.front().deadline - now : 0;
    if(deferred() && left > 25) left = 25;
    if(uv_timer_start(
           &deadline_,
           [](uv_timer_t* timer) {
             auto* self = static_cast<QueuedTransport*>(timer->data);
             self->flush_deferred();
             self->pump();
             if(!self->pending_.empty()) {
               uv_update_time(self->loop_);
               if(self->pending_.front().deadline <= uv_now(self->loop_)) {
                 stdio::line(stderr,
                             {"Native physical queue: delivery receipt deadline expired; extent unresolved (kind=",
                              std::to_string(static_cast<unsigned>(self->pending_.front().kind)), " pending=", std::to_string(self->pending_.size()), ")"});
                 self->receipt_failure("receipt_deadline");
               } else self->arm_deadline();
             }
           },
           left, 0))
      fault("timer_start");
  }
  void joined(bool ok) noexcept {
    clean_ = clean_ && ok;
    joined_ = true;
    notify();
  }
  void release_port() noexcept {
    if(!port_) return joined(true);
    port_->request_close(loop_, OpeningDone{[this](bool ok) { joined(ok); }});
  }
  void join_handle() noexcept {
    if(!--handles_to_join_) release_port();
  }
  void pump() noexcept {
    if(closing_ || failure_ || !opened_) return;
    for(unsigned i = 0; i < limit && input_.size() < limit; ++i) {
      auto taken = port_->take_input();
      if(auto* error = std::get_if<QueueRead>(&taken)) {
        if(*error == QueueRead::failed) fault("ingress_read", 0);
        break;
      }
      auto message = std::get<QueuedHumanInput>(transfer::move(taken));
      if(!field(message.actor) || !field(message.request) || message.route_token <= last_route_token_) {
        fault("ingress_identity", 0);
        break;
      }
      last_route_token_ = message.route_token;
      const auto offered = message.interaction ? port_->capabilities() : ChannelCapabilities::none;
      if(message.interaction &&
         (!supports(offered, ChannelCapabilities::interaction) ||
          (message.interaction->kind == HumanInteractionKind::model_menu &&
           (!supports(offered, ChannelCapabilities::model_menu) || message.interaction->input)) ||
          (message.interaction->kind == HumanInteractionKind::control_panel &&
           (!supports(offered, ChannelCapabilities::control_panel) || message.interaction->input)) ||
          (message.interaction->kind == HumanInteractionKind::reset_confirmation &&
           (!supports(offered, ChannelCapabilities::reset_confirmation) || message.interaction->input)) ||
          (message.interaction->kind == HumanInteractionKind::model_confirmation &&
           (!supports(offered, ChannelCapabilities::model_confirmation) || message.interaction->input)) ||
          (message.interaction->kind == HumanInteractionKind::cache_notice &&
           (!supports(offered, ChannelCapabilities::cache_notice) || message.interaction->input)) ||
          !std::holds_alternative<std::string>(message.body) || !std::get<std::string>(message.body).empty() || !field(message.interaction->id) ||
          !field(message.interaction->token) || message.interaction->id.size() > 256 || message.interaction->token.size() > 256 ||
          (message.interaction->input &&
           (message.interaction->input->size() > history::human_text_limit || message.interaction->input->find('\0') != std::string::npos)))) {
        fault("interaction", 0);
        break;
      }
      if(auto* plain = std::get_if<std::string>(&message.body); plain && plain->size() > history::human_text_limit) {
        fault("text_limit", 0);
        break;
      }
      input_.push_back(transfer::move(message));
      if(!port_->accept_input(&input_.back())) return receipt_failure("ingress_ack");
      if(supports(offered, ChannelCapabilities::selection_ack)) admitted_selection(&input_.back());
      notify();
    }
    if(failure_) return;
    for(unsigned i = 0; i < limit && receipts_.size() < limit && !failure_; ++i) {
      auto taken = port_->take_receipt();
      if(auto* error = std::get_if<QueueRead>(&taken)) {
        if(*error == QueueRead::failed) receipt_failure("receipt_read");
        break;
      }
      auto receipt = std::get<QueuedHumanReceipt>(transfer::move(taken));
      // The bounded ledger stays in admission order for the deadline timer.
      auto found = std::ranges::find(pending_, receipt.ticket, &Credit::ticket);
      if(found == pending_.end() || found->completed || found->unsubmitted || receipt.written > found->extent ||
         (receipt.code == LocalDeliveryCode::ok && receipt.written != found->extent)) {
        stdio::line(stderr, {"native queue receipt ticket=", std::to_string(receipt.ticket),
                             " expected_extent=", std::to_string(found == pending_.end() ? std::size_t{} : found->extent),
                             " written=", std::to_string(receipt.written), " result=", std::to_string(static_cast<unsigned>(receipt.code))});
        return receipt_failure(found == pending_.end() ? "unknown_or_retired_ticket" : found->completed ? "duplicate_ticket" : "receipt_extent");
      }
      if(!found->task && !found->notice) {
        auto active = active_.find(found->route.request);
        if(active == active_.end() || active->second.route != found->route) return receipt_failure("receipt_route");
        // A terminal can complete first. Only its own earlier preview must
        // settle before the Hub may retire this route.
        if(found->kind == LocalDeliveryKind::terminal && active->second.preview) {
          found->completed.emplace(receipt);
          continue;
        }
        if(found->kind == LocalDeliveryKind::terminal) active_.erase(active);
        else active->second.preview = false;
      }
      auto credit = std::exchange(*found, {});
      pending_.erase(found);
      if(credit.notice) {
        arm_deadline();
        credit.notice(receipt.code);
      } else {
        auto result = credit.task && receipt.code != LocalDeliveryCode::ok && receipt.written ? LocalDeliveryCode::cleanup : receipt.code;
        receipts_.push_back({result, credit.route, receipt.written, credit.extent, 0, 0, credit.kind});
        if(credit.kind == LocalDeliveryKind::preview) {
          auto terminal = pending_.begin();
          while(terminal != pending_.end() && (!terminal->completed || terminal->route != credit.route)) ++terminal;
          if(terminal != pending_.end()) {
            auto done = *terminal->completed;
            receipts_.push_back({done.code, terminal->route, done.written, terminal->extent, 0, 0, terminal->kind});
            active_.erase(terminal->route.request);
            pending_.erase(terminal);
          }
        }
        arm_deadline();
      }
      notify();
    }
  }
  // A terminal needs a credit even if a preview or a detached notice is
  // concurrently awaiting its receipt. Never sell that credit twice.
  std::size_t occupied() const noexcept {
    std::size_t count = pending_.size() + receipts_.size();
    for(auto it = active_.cbegin(); it != active_.cend(); ++it)
      if(!it->second.terminal) ++count;
    return count;
  }
  bool capacity(std::size_t count) const noexcept {
    return !deferred() && count <= limit - active_.size() && occupied() + count <= limit && next_scope_ <= human_scope_mask &&
           count <= human_scope_mask - next_scope_ + 1 && next_request_ && next_ticket_ && count <= UINT64_MAX - next_request_ &&
           count <= UINT64_MAX - next_ticket_;
  }
  LocalSocketMessage accept(QueuedHumanInput input) noexcept {
    HumanReplyRoute route{prefix_ + next_scope_++, next_request_++};
    active_.emplace(route.request, Active{route, input.request, input.actor, input.route_token});
    return {{route, std::exchange(input.body, {}), std::exchange(input.actor, {})}, std::exchange(input.request, {}), std::exchange(input.interaction, {})};
  }
  LocalDeliveryAdmission send(HumanReplyRoute route, std::optional<std::string> request, channel::HumanFrames frames, LocalDeliveryKind kind) noexcept {
    auto found = active_.find(route.request);
    if(closing_ || failure_ || found == active_.end() || found->second.route != route || (request && *request != found->second.request))
      return {LocalDeliveryCode::wrong_route, route, 0, kind};
    auto* value = &found->second;
    if(value->terminal || (kind == LocalDeliveryKind::preview && (value->preview || !capacity(1))) || pending_.size() >= limit)
      return {LocalDeliveryCode::busy, route, 0, kind};
    if(!supports(port_->capabilities(), ChannelCapabilities::interaction))
      for(auto frame = frames.cbegin(); frame != frames.cend(); ++frame)
        if(std::holds_alternative<channel::InteractiveCard>(*frame)) return {LocalDeliveryCode::invalid_frame, route, 0, kind};
    auto size = extent(frames);
    if(!size || !next_ticket_) return {LocalDeliveryCode::frame_limit, route, 0, kind};
    auto ticket = next_ticket_;
    QueuedHumanPresentation offer{ticket, value->request, value->token, transfer::move(frames), *size, kind};
    std::optional<QueuedHumanPresentation> blocked;
    LocalDeliveryCode code;
    if(kind == LocalDeliveryKind::terminal) {
      code = deferred() ? LocalDeliveryCode::busy : port_->submit(offer);
      if(code == LocalDeliveryCode::busy) blocked.emplace(transfer::move(offer));
    } else code = port_->submit(transfer::move(offer));
    if(code != LocalDeliveryCode::ok && (kind != LocalDeliveryKind::terminal || code != LocalDeliveryCode::busy)) {
      if(code != LocalDeliveryCode::busy) fault("submit", static_cast<int>(code));
      return {code, route, 0, kind};
    }
    ++next_ticket_;
    uv_update_time(loop_);
    pending_.push_back({ticket, route, *size, kind, uv_now(loop_) + receipt_timeout_ms});
    if(blocked) pending_.back().unsubmitted.emplace(*transfer::move(blocked));
    if(kind == LocalDeliveryKind::terminal) value->terminal = true;
    else value->preview = true;
    // Timer failure synchronously retires active routes. Finish using value first.
    arm_deadline();
    notify();
    return {LocalDeliveryCode::ok, route, *size, kind};
  }

public:
  LocalDeliveryAdmission present_attachment(HumanReplyRoute route, TaskAttachment) noexcept {
    return {LocalDeliveryCode::wrong_route, route, 0, LocalDeliveryKind::preview};
  }
  QueuedTransport(uv_loop_s* loop, channel::ExternalChannelDeclaration declaration, std::uint64_t prefix, port::Owner<HumanQueuePort> port)
      : loop_(loop), declaration_(transfer::move(declaration)), prefix_(prefix), port_(transfer::move(port)) {}
  ~QueuedTransport() {
    if((poll_initialized_ || deadline_initialized_) && !joined_) std::terminate();
  }
  void cancel_open() noexcept {
    if(port_ && !opened_) port_->isolate(nullptr);
  }
  bool prepare_open(std::string root, OpeningDone done) noexcept {
    return port_ && port_->prepare(loop_, transfer::move(root), declaration_, transfer::move(done));
  }
  bool start(std::string root, std::optional<std::string> binding) noexcept {
    if(binding || opened_ || closing_ || !port_) return false;
    if(!port_->open(transfer::move(root), declaration_)) return false;
    opened_ = true;
    fd_ = port_->wake_fd();
    const auto flags = fd_ < 0 ? -1 : posix::file_flags(fd_);
    if(flags < 0 || !(flags & O_NONBLOCK) || uv_poll_init(loop_, &poll_, fd_)) return false;
    poll_initialized_ = true;
    uv_handle_set_data(interop::uv_handle(&poll_), this);
    if(uv_poll_start(&poll_, UV_READABLE, [](uv_poll_t* handle, int status, int) {
         auto* self = static_cast<QueuedTransport*>(handle->data);
         if(status < 0) {
           self->fault("poll", status);
           return;
         }
         // A byte announces that at least one queue can be observed. Do not
         // assume a one-to-one relationship between notices and values.
         if(self->port_->framed_ingress()) {
           if(!self->port_->receive_ready()) return self->receipt_failure("framed_read");
           self->pump();
           return;
         }
         char bytes[256];
         auto n = ::read(self->fd_, bytes, sizeof(bytes));
         if(n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
           self->fault("notify_read", n == 0 ? 0 : errno);
           return;
         }
         self->pump();
       }))
      return false;
    if(uv_timer_init(loop_, &deadline_)) return false;
    deadline_initialized_ = true;
    uv_handle_set_data(interop::uv_handle(&deadline_), this);
    pump(); // preloaded values are valid even before the first wake
    return true;
  }
  ChannelCapabilities capabilities() const noexcept { return opened_ && !closing_ ? port_->capabilities() : ChannelCapabilities::none; }
  bool failed() const noexcept { return failure_; }
  bool ready() const noexcept { return opened_ && !closing_ && (failure_ ? !listener_error_reported_ : !input_.empty() && capacity(1)); }
  std::string auth_fields() noexcept {
    if(!opened_ || closing_ || failure_ || reserved() || !input_.empty() || output_pending() || cache_pending()) return {};
    return port_->auth_fields();
  }
  void request_fence(bool pause, FenceDone done) noexcept {
    if(auto immediate = local_fence(pause)) return done(*immediate);
    port_->request_fence(loop_, pause, transfer::move(done));
  }
  IngressFence fence(bool pause) noexcept {
    if(auto immediate = local_fence(pause)) return *immediate;
    return port_->fence(pause);
  }
  std::optional<IngressFence> local_fence(bool pause) noexcept {
    // The broken stream has already stopped polling. The Hub acknowledges
    // isolation only if a recovery socket survives. Reload replaces the port.
    if(opened_ && !closing_ && failure_) {
      if(!pause) return IngressFence::failed;
      listener_error_reported_ = true;
      return IngressFence::ready;
    }
    if(!opened_ || closing_ || failure_) return IngressFence::failed;
    if(pause && (reserved() || !input_.empty() || output_pending() || cache_pending())) return IngressFence::busy;
    return {};
  }
  bool reserved() const noexcept {
    for(auto it = active_.cbegin(); it != active_.cend(); ++it)
      if(!it->second.terminal) return true;
    return false;
  }
  std::size_t buffered_messages() const noexcept { return input_.size(); }
  void interject(InterjectionBatch* batch, std::size_t credits) noexcept {
    if(!opened_ || closing_ || failure_) return;
    auto route = batch->opening;
    auto active = active_.find(route.request);
    const bool home = active != active_.end() && active->second.route == route;
    if(home && active->second.terminal) return;
    std::size_t count = 0;
    for(auto item = input_.cbegin(); item != input_.cend() && count < credits && capacity(count + 1); ++item) {
      auto* text = std::get_if<std::string>(&item->body);
      InterjectionKey key{prefix_, item->route_token, item->request};
      if(item->interaction || !text || text->empty() || !batch->accepts(&key, text->size()) || text->find('\0') != text->npos || !ir::valid_utf8(*text) ||
         control::slash_candidate(*text, false))
        break;
      batch->append(transfer::move(key), *text);
      ++count;
    }
    if(!count) return;
    batch->commits.emplace_back([this, count, home, route](InterjectionBatch* committed) {
      // First remove every committed input. A send failure may isolate
      // this mount and retain only the unconsumed tail for recovery.
      std::vector<LocalSocketMessage> members;
      members.reserve(count);
      for(std::size_t n = 0; n < count; ++n) {
        members.push_back(accept(std::exchange(input_.front(), {})));
        input_.pop_front();
      }
      for(auto member : transfer::Drain{transfer::move(members)}) {
        channel::HumanFrames frames;
        auto origin = active_.find(route.request);
        if(!home || origin == active_.end() || member.envelope.actor != origin->second.actor) frames.emplace_back(channel::TextDelta{interjection_ack});
        frames.emplace_back(channel::Completed{channel::CompletionKind::control, channel::FinishReason::stop});
        committed->receipts.push_back(deliver(member.envelope.route, std::exchange(member.request_id, {}), transfer::move(frames)));
        if(!committed->receipts.back().accepted() && !failure_) fault("merge_delivery");
      }
      notify();
    });
  }
  LocalSocketInput take() noexcept {
    if(failure_) return report_failure();
    if(!opened_ || closing_) return LocalSocketError::stopped;
    if(input_.empty() || reserved() || !capacity(1)) return LocalSocketError::pending;
    auto accepted = accept(std::exchange(input_.front(), {}));
    input_.pop_front();
    return accepted;
  }
  std::optional<LocalImmediateRequest> take_immediate(bool interrupt, bool side, HumanImmediateResolver resolver) noexcept {
    pump();
    if(failure_ || !opened_ || closing_ || !capacity(1)) return {};
    for(auto it = input_.begin(); it != input_.end(); ++it) {
      auto* plain = std::get_if<std::string>(&it->body);
      // The request and physical token pin each reply independently.
      if(it->interaction || !plain) continue;
      auto kind = resolver ? resolver(*plain) : human_immediate_candidate(*plain);
      if(!kind || (*kind == HumanImmediateControl::interrupt && !interrupt) || (*kind == HumanImmediateControl::side_question && !side)) continue;
      auto accepted = accept(std::exchange(*it, {}));
      input_.erase(it);
      return LocalImmediateRequest{transfer::move(accepted), *kind};
    }
    return {};
  }
  LocalDeliveryAdmission deliver(HumanReplyRoute route, std::string request, channel::HumanFrames frames) noexcept {
    return send(route, transfer::move(request), transfer::move(frames), LocalDeliveryKind::terminal);
  }
  LocalDeliveryAdmission deliver_immediate(HumanReplyRoute route, std::string request, channel::HumanFrames frames) noexcept {
    return deliver(route, transfer::move(request), transfer::move(frames));
  }
  bool tool_activity() const noexcept { return accepts_echo() && port_->tool_activity(); }
  bool accepts_echo() const noexcept { return port_ && port_->echo_fd() >= 0; }
  LocalDeliveryAdmission post_echo(HumanReplyRoute route, ir::Json frame) noexcept {
    constexpr auto kind = LocalDeliveryKind::preview;
    auto it = active_.find(route.request);
    if(closing_ || failure_ || it == active_.end() || it->second.route != route || it->second.terminal || port_->echo_fd() < 0)
      return {LocalDeliveryCode::wrong_route, route, 0, kind};
    // Only a token for a live response handle on this exact mount. Never
    // transfer or reconstruct a private route, never join a physical ACK.
    wire_json::put(&frame, "route_token", it->second.token);
    auto bytes = ir::Json::to_msgpack(frame);
    if(bytes.size() > 32768) return {LocalDeliveryCode::frame_limit, route, 0, kind};
    auto sent = ::send(port_->echo_fd(), bytes.data(), bytes.size(), MSG_DONTWAIT);
    auto code = sent == static_cast<ssize_t>(bytes.size())                                  ? LocalDeliveryCode::ok
                : sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS) ? LocalDeliveryCode::busy
                : sent < 0 && errno == EMSGSIZE                                             ? LocalDeliveryCode::frame_limit
                                                                                            : LocalDeliveryCode::io;
    return {code, route, 0, kind};
  }
  LocalDeliveryAdmission present_preview(HumanReplyRoute route, channel::HumanFrames frames) noexcept {
    return send(route, {}, transfer::move(frames), LocalDeliveryKind::preview);
  }
  std::optional<LocalDeliveryReceipt> take_delivery() noexcept {
    if(receipts_.empty()) return {};
    auto receipt = receipts_.front();
    receipts_.pop_front();
    pump();
    return receipt;
  }
  bool output_pending() const noexcept { return (!failure_ && !pending_.empty()) || !receipts_.empty(); }
  std::optional<HumanRouteFacts> route_facts(HumanReplyRoute route, std::string endpoint, std::string request, std::string, bool remember) noexcept {
    auto found = active_.find(route.request);
    if(found == active_.end() || found->second.route != route || found->second.request != request || found->second.terminal) return {};
    auto snapshot = port_->route_snapshot(
        {request, found->second.token, remember && supports(port_->capabilities(), ChannelCapabilities::sleep_notice | ChannelCapabilities::cache_notice)});
    if(!snapshot.reply_target || !field(*snapshot.reply_target)) return {};
    auto scope = endpoint + ":" + found->second.actor;
    if(remember && supports(port_->capabilities(), ChannelCapabilities::sleep_notice | ChannelCapabilities::cache_notice)) {
      auto next = channel::UserRoute{endpoint, declaration_.kind, *snapshot.reply_target, scope, transfer::move(request)};
      if(!observed_ || *observed_ != next) hot_result_admitted_ = false;
      observed_.emplace(transfer::move(next));
    }
    return HumanRouteFacts{transfer::move(snapshot).reply_target.value(), transfer::move(scope)};
  }
  std::optional<HumanRouteFacts> task_default() const noexcept {
    if(!opened_ || closing_ || failure_) return {};
    return port_->task_default();
  }
  LocalDeliveryAdmission task_notice(channel::UserRoute route, std::string id, TaskContent content) noexcept {
    if(!opened_ || closing_ || failure_ || route.endpoint != declaration_.endpoint || route.channel != declaration_.kind || !field(route.scope) ||
       !field(route.reply_target) || !field(id))
      return {LocalDeliveryCode::wrong_route, {}};
    if(!capacity(1)) return {LocalDeliveryCode::busy, {}};
    // A detached notification has its own ticket and never retires a live turn.
    auto ticket = next_ticket_++;
    auto code =
        port_->submit_task_notice({ticket, std::exchange(route.scope, {}), std::exchange(route.reply_target, {}), transfer::move(id), transfer::move(content)});
    if(code != LocalDeliveryCode::ok) {
      if(code == LocalDeliveryCode::cleanup) fault("task_submit", static_cast<int>(code));
      return {code, {}};
    }
    HumanReplyRoute address{prefix_ + next_scope_++, next_request_++};
    uv_update_time(loop_);
    pending_.push_back({ticket, address, 1, LocalDeliveryKind::terminal, uv_now(loop_) + receipt_timeout_ms, {}, true});
    arm_deadline();
    notify();
    return {code, address, 1, LocalDeliveryKind::terminal};
  }
  LocalDeliveryCode maintenance_notice(channel::UserRoute route, MaintenanceNoticeDone done) noexcept {
    if(!opened_ || closing_ || failure_ || !done || !supports(port_->capabilities(), ChannelCapabilities::sleep_notice) || !observed_ || *observed_ != route ||
       !route.correlation)
      return LocalDeliveryCode::wrong_route;
    if(!capacity(1)) return LocalDeliveryCode::busy;
    auto ticket = next_ticket_;
    auto code = port_->submit_sleep_notice({ticket, std::exchange(route.correlation, {}).value(), std::exchange(route.reply_target, {})});
    if(code != LocalDeliveryCode::ok) return code;
    ++next_ticket_;
    uv_update_time(loop_);
    pending_.push_back({ticket, {}, sleep_notice_text.size(), LocalDeliveryKind::terminal, uv_now(loop_) + receipt_timeout_ms, transfer::move(done)});
    arm_deadline();
    notify();
    return code;
  }
  LocalDeliveryCode cache_notice(channel::UserRoute route, CacheNoticeProjection value, CacheNoticeDone done) noexcept {
    if(!opened_ || closing_ || failure_ || !done || !supports(port_->capabilities(), ChannelCapabilities::cache_notice) || !route.correlation)
      return LocalDeliveryCode::wrong_route;
    if(auto* result = std::get_if<CacheHotResult>(&value)) {
      if(!capacity(1)) return LocalDeliveryCode::busy;
      if(!supports(capabilities(), ChannelCapabilities::cache_hot_result) || !observed_ || *observed_ != route || hot_result_admitted_)
        return LocalDeliveryCode::wrong_route;
      if(!result->identity.starts_with("cache_warm_") || result->identity.size() > 256 || !field(result->identity) ||
         cache_hot_outcome(result->outcome).empty() || ((result->proposal || result->proposal_unconfirmed) && result->outcome != CacheHotOutcome::compacted) ||
         (result->proposal && (result->proposal_unconfirmed || result->proposal->empty() || result->proposal->size() > 1024 * 1024 ||
                               result->proposal->find('\0') != std::string::npos)))
        return LocalDeliveryCode::invalid_frame;
      const auto ticket = next_ticket_;
      auto code = port_->submit_cache_notice({ticket, *route.correlation, route.reply_target, transfer::move(value)});
      if(code != LocalDeliveryCode::ok) {
        if(code == LocalDeliveryCode::io || code == LocalDeliveryCode::timeout || code == LocalDeliveryCode::cleanup)
          fault("cache_notice_submit", static_cast<int>(code));
        return code;
      }
      hot_result_admitted_ = true;
      ++next_ticket_;
      uv_update_time(loop_);
      pending_.push_back({ticket, {}, 1, LocalDeliveryKind::terminal, uv_now(loop_) + receipt_timeout_ms, transfer::move(done)});
      arm_deadline();
      notify();
      return code;
    }
    auto* card = std::get_if<CacheNoticeCard>(&value);
    auto identity = transfer::inspect(&value, [](auto const* item) { return item->identity; });
    if(!identity.starts_with("cache_warm_") || identity.size() > 256 || !field(identity)) return LocalDeliveryCode::invalid_frame;
    auto found = cache_routes_.find(identity);
    if(card) {
      if(!observed_ || *observed_ != route || found != cache_routes_.end()) return LocalDeliveryCode::wrong_route;
      if(cache_routes_.size() >= limit) return LocalDeliveryCode::busy;
      if(!field(card->compact) || !field(card->dismiss) || !field(card->disable) || card->compact.size() > 256 || card->dismiss.size() > 256 ||
         card->disable.size() > 256 || card->compact == card->dismiss || card->compact == card->disable || card->dismiss == card->disable ||
         !card->context_tokens || !card->remaining_seconds || cache_notice_reason(card->fallback).empty())
        return LocalDeliveryCode::invalid_frame;
    } else {
      if(found == cache_routes_.end() || found->second.route != route) return LocalDeliveryCode::wrong_route;
      // Exactly one retirement attempt. Once handed off, pending_ owns the
      // physical receipt. No later consumer can retry a failed withdrawal.
      bool owned = !found->second.choices;
      cache_routes_.erase(found);
      if(owned) return LocalDeliveryCode::channel_owned;
    }
    if(!capacity(1)) return LocalDeliveryCode::busy;
    std::optional<std::array<std::string, 3>> choices;
    if(card) choices.emplace(std::array{card->compact, card->dismiss, card->disable});
    auto ticket = next_ticket_;
    auto code = port_->submit_cache_notice({ticket, *route.correlation, route.reply_target, transfer::move(value)});
    if(code != LocalDeliveryCode::ok) {
      // A lost admission receipt is not evidence that no SDK effect
      // escaped the language boundary. Fence the uncertain transport.
      if(code == LocalDeliveryCode::io || code == LocalDeliveryCode::timeout || code == LocalDeliveryCode::cleanup)
        fault("cache_card_submit", static_cast<int>(code));
      return code;
    }
    if(choices) cache_routes_.emplace(transfer::move(identity), CacheRoute{transfer::move(route), transfer::move(choices)});
    ++next_ticket_;
    uv_update_time(loop_);
    pending_.push_back({ticket, {}, 1, LocalDeliveryKind::terminal, uv_now(loop_) + receipt_timeout_ms, transfer::move(done)});
    arm_deadline();
    notify();
    return code;
  }
  void close_wakeup(std::function<void()> wake) noexcept {
    if(wake) wake_.emplace(transfer::move(wake));
    else wake_.reset();
  }
  bool close_started() const noexcept { return closing_; }
  void begin_close() noexcept {
    if(closing_) return;
    closing_ = true;
    clean_ = clean_ && pending_.empty() && receipts_.empty() && !cache_pending();
    fail_notices(LocalDeliveryCode::cleanup);
    observed_.reset();
    cache_routes_.clear();
    input_.clear();
    active_.clear();
    handles_to_join_ = unsigned(poll_initialized_) + unsigned(deadline_initialized_);
    if(!handles_to_join_) return release_port();
    auto closed = [](uv_handle_t* handle) { static_cast<QueuedTransport*>(handle->data)->join_handle(); };
    if(poll_initialized_) {
      if(uv_poll_stop(&poll_)) clean_ = false;
      uv_close(interop::uv_handle(&poll_), closed);
    }
    if(deadline_initialized_) {
      if(uv_timer_stop(&deadline_)) clean_ = false;
      uv_close(interop::uv_handle(&deadline_), closed);
    }
  }
  std::optional<bool> finish_close() noexcept {
    if(!joined_) return {};
    wake_.reset();
    return clean_;
  }
  bool close() noexcept {
    begin_close();
    while(!joined_)
      if(!uv_run(loop_, UV_RUN_ONCE) && !joined_) std::terminate();
    return finish_close().value_or(false);
  }
};
}
port::Owner<HumanPhysicalTransport> make_queued_human_transport(uv_loop_s* loop, channel::ExternalChannelDeclaration declaration, std::uint64_t prefix,
                                                                port::Owner<HumanQueuePort> port) noexcept {
  if(!loop || !port) return {};
  return port::create<HumanPhysicalTransport, QueuedTransport>(loop, transfer::move(declaration), prefix, transfer::move(port));
}
}
