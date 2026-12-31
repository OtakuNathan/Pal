#include <pal_native/bind_once.hpp>
#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/drain.hpp"
#include "pal_native/read_range.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "sidecar_channel.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "sidecar_catalogue.hpp"
#include "../channel/endpoint_data.hpp"
#include <charconv>
#include <deque>
#include <map>
#include <unistd.h>

namespace pal::native_v1::bootstrap::sidecar_host {
namespace {
std::string key(std::string const* generation) { return "channel:" + *generation; }
Json entries(channel::CommandMenu const* value) {
  Json list = Json::array();
  for(auto item = value->entries.cbegin(); item != value->entries.cend(); ++item) list.push_back(Json::array({item->name, item->description}));
  return list;
}
Json frame(channel::HumanFrame value) {
  return std::visit(
      [](auto v) -> Json {
        using T = decltype(v);
        if constexpr(std::is_same_v<T, channel::TextDelta>) return Json::array({"text", std::exchange(v.text, {})});
        else if constexpr(std::is_same_v<T, channel::ControlText>) return Json::array({"text", std::exchange(v.human, {})});
        else if constexpr(std::is_same_v<T, channel::Completed>)
          return Json::array({"complete", v.kind == channel::CompletionKind::generation ? "generation" : "control",
                              v.reason == channel::FinishReason::stop ? "stop" : "interrupted"});
        else if constexpr(std::is_same_v<T, channel::PresentationFailure>)
          return Json::array({"failure", v.kind == channel::FailureKind::terminal ? "terminal" : "generation",
                              v.human.empty() ? std::exchange(v.diagnostic, {}) : std::exchange(v.human, {})});
        else if constexpr(std::is_same_v<T, channel::InteractiveCard>)
          return Json::array({"interaction",
                              v.mode == channel::InteractionMode::open     ? "open"
                              : v.mode == channel::InteractionMode::update ? "update"
                                                                           : "resolve",
                              std::exchange(v.projection, {})});
        else return Json::array({"message_end"});
      },
      transfer::move(value));
}
Json projection(CacheNoticeProjection value) {
  return std::visit(
      [](auto v) -> Json {
        using T = decltype(v);
        if constexpr(std::is_same_v<T, CacheNoticeCard>)
          return Json::array(
              {"show", v.identity, v.compact, v.dismiss, v.disable, v.context_tokens, v.remaining_seconds, std::string(cache_notice_reason(v.fallback))});
        else if constexpr(std::is_same_v<T, CacheHotResult>)
          return Json::array(
              {"result", v.identity, std::string(cache_hot_outcome(v.outcome)), v.proposal ? Json(*v.proposal) : Json(nullptr), v.proposal_unconfirmed});
        else return Json::array({"withdraw", v.identity});
      },
      transfer::move(value));
}
Json content(TaskContent value) {
  return std::visit(
      [](auto v) -> Json {
        using T = decltype(v);
        if constexpr(std::is_same_v<T, std::string>) return v;
        else if constexpr(std::is_same_v<T, TaskCard>)
          return Json::array({v.mode == TaskCardMode::memory ? "memory" : v.mode == TaskCardMode::resolve ? "resolve" : "open", v.projection});
        else return Json::array({v.path, v.name, v.mime, v.caption, v.sha256});
      },
      transfer::move(value));
}
struct PhysicalRecord {
  Json row, bindings;
};
std::optional<PhysicalRecord> record(std::string const* root, channel::ExternalChannelDeclaration const* endpoint) {
  namespace data = channel::endpoint_data;
  data::Owner source;
  if(!source.configure(*root + "/pal.sqlite3").ok()) return {};
  auto reply = source.apply(data::Get{endpoint->endpoint});
  if(!reply.status.ok() || reply.rows.size() != 1) return {};
  auto const* row = &reply.rows.front();
  if(row->id != endpoint->endpoint || row->kind != endpoint->kind || !row->enabled || row->detached) return {};
  auto peers = source.apply(data::List{endpoint->kind, false});
  if(!peers.status.ok()) return {};
  auto bindings = Json::array();
  for(auto peer = peers.rows.cbegin(); peer != peers.rows.cend(); ++peer) bindings.push_back(Json::array({peer->id, peer->binding}));
  return PhysicalRecord{Json::array({row->id, row->kind, row->binding, row->enabled, row->max_chars ? Json(*row->max_chars) : Json(nullptr),
                                     row->parse_mode ? Json(*row->parse_mode) : Json(nullptr), row->segment, row->preserve, row->typing, row->receipt,
                                     row->edit, row->metadata, row->policy, row->created, row->updated, nullptr}),
                        transfer::move(bindings)};
}
std::optional<QueuedHumanInput> ingress(Json row) {
  if(!row.is_array() || row.size() != 4 || !row[0].is_string() || !row[1].is_string() || !row[2].is_number_unsigned()) return {};
  QueuedHumanInput item{row[0].get<std::string>(), row[1].get<std::string>(), row[2].get<Id>(), std::string{}};
  auto* body = &row[3];
  if(body->is_string()) item.body.emplace<std::string>(std::exchange(*body->get_ptr<std::string*>(), {}));
  else if(!body->is_array()) return {};
  else if(body->size() == 4 && (*body)[0].is_string()) {
    using K = HumanInteractionKind;
    constexpr std::pair<std::string_view, K> types[] = {{"interaction", K::memory_review}, {"model_confirmation", K::model_confirmation},
                                                        {"cache_notice", K::cache_notice}, {"reset_confirmation", K::reset_confirmation},
                                                        {"model_menu", K::model_menu},     {"control_panel", K::control_panel}};
    auto found = read_range::first(std::begin(types), std::end(types), [body](auto const* choice) { return (*body)[0] == choice->first; });
    if(found == std::end(types) || !(*body)[1].is_string() || !(*body)[2].is_string() ||
       (!(*body)[3].is_null() && (!(*body)[3].is_string() || found->second != K::memory_review)))
      return {};
    item.interaction.emplace(HumanInteractionSelection{(*body)[1].get<std::string>(), (*body)[2].get<std::string>(), {}, found->second});
    if((*body)[3].is_string()) item.interaction->input.emplace((*body)[3].get<std::string>());
  } else {
    if(body->size() > history::human_part_limit) return {};
    history::HumanBody rich;
    for(auto part = (*body).begin(); part != (*body).end(); ++part) {
      if(!part->is_array() || part->size() < 2 || !(*part)[1].is_string()) return {};
      auto text = std::exchange(*(*part)[1].get_ptr<std::string*>(), {});
      if((*part)[0] == "text" && part->size() == 2) rich.parts.emplace_back(history::HumanText{transfer::move(text)});
      else if((*part)[0] == "image" && part->size() == 3 && (*part)[2].is_string())
        rich.parts.emplace_back(history::HumanInlineImage{transfer::move(text), (*part)[2].get<std::string>()});
      else return {};
    }
    item.body.emplace<history::HumanBody>(transfer::move(rich));
  }
  return item;
}
// The loop owns the completion until uv_close. Only the one-shot writer
// crosses the lane boundary. No channel object ever enters the Hub thread.
class LoopReply final {
  uv_async_t wake_{};
  DeviceDone finish_;
  struct Mailbox {
    uv_async_t* wake;
    Reply value{};
  } box_{&wake_};
  struct Sender {
    std::optional<lease::access::exclusive_access<Mailbox, lease::access::shared>> writer;
    void operator()(Reply result) noexcept {
      auto* wake = (*writer)->wake;

      lease::access::make_rw((*writer)->value).assign(transfer::move(result));
      writer.reset();
      uv_async_send(wake);
    }
  };

public:
  explicit LoopReply(DeviceDone finish) : finish_(transfer::move(finish)) {}
  template <class F> static bool send(uv_loop_t* loop, DevicePost const* post, DeviceCall call, F finish) noexcept {
    auto receipt = std::make_unique<LoopReply>(DeviceDone{transfer::move(finish)});
    if(uv_async_init(loop, &receipt->wake_, [](uv_async_t* notice) {
         auto* self = static_cast<LoopReply*>(notice->data);
         auto done = self->finish_.take();
         auto reply = std::exchange(self->box_.value, {});
         uv_close(interop::uv_handle(notice), [](uv_handle_t* h) { std::unique_ptr<LoopReply> joined(static_cast<LoopReply*>(h->data)); });
         done(transfer::move(reply));
       })) {
      receipt->finish_({});
      return true;
    }
    auto* ticket = receipt.release();
    uv_handle_set_data(interop::uv_handle(&ticket->wake_), ticket);

    if(!(*post)(transfer::move(call), DeviceDone{Sender{lease::access::make_rw<lease::access::shared>(ticket->box_)}})) uv_async_send(&ticket->wake_);
    return true;
  }
};
class Queue final {
  ChannelRecovery* recovery_;
  std::string endpoint_;
  Id restored_{};
  std::string cursor_;
  bool ack_{};
  DevicePost post_;
  LanguageRuntimeOptions runtime_;
  std::string ticket_, generation_, name_, auth_;
  channel::CommandMenu menu_;
  QueueOpenReceipt opened_;
  bool activity_{}, attempted_{};
  transport::Socket stream_, echo_;
  Id link_{}, last_{};
  std::deque<QueuedHumanInput> arrivals_;
  std::deque<QueuedHumanReceipt> receipts_;
  std::map<std::string, std::pair<Id, std::string>> targets_;
  sidecar::w::bytes packet_ = sidecar::w::bytes(sidecar::rpc::header_size);
  std::size_t used_{};
  std::string fragments_;
  bool decode(Json row) {
    if(!row.is_object()) return false;
    if(row.contains("input") && row.contains("target")) {
      auto input = ingress(std::exchange(row["input"], {}));
      auto* target = &row["target"];
      if(!input || (!target->is_null() && !target->is_string()) || arrivals_.size() >= 128 || targets_.size() >= 256) return false;
      if(target->is_string() && !targets_.emplace(input->request, std::pair{input->route_token, target->get<std::string>()}).second) return false;
      if(ack_ && row.contains("cursor")) {
        if(!cursor_.empty() || !row["cursor"].is_string() || !arrivals_.empty()) return false;
        cursor_.assign(row["cursor"].get<std::string>());
        if(cursor_.empty() || cursor_.size() > 128) return false;
      }
      arrivals_.push_back(*transfer::move(input));
      return true;
    }
    if(!row.contains("receipt")) return false;
    auto const* r = &row["receipt"];
    if(!r->is_array() || r->size() != 3 || !read_range::all(r->begin(), r->end(), [](auto const* v) { return v->is_number_unsigned(); }) || (*r)[1] > 2 ||
       receipts_.size() >= 128)
      return false;
    receipts_.push_back({(*r)[0].get<Id>(),
                         (*r)[1] == 0   ? LocalDeliveryCode::ok
                         : (*r)[1] == 2 ? LocalDeliveryCode::cleanup
                                        : LocalDeliveryCode::io,
                         (*r)[2].get<size_t>()});
    return true;
  }
  bool consume() {
    auto decoded = sidecar::decode(sidecar::w::view(packet_));
    if(!decoded || decoded.value.method != sidecar::Peer::id || decoded.value.attachment != link_ || decoded.value.serial != last_ + 1) return false;
    auto const* bytes = &decoded.value.body;
    if(bytes->empty() || (*bytes)[0] < 0 || (*bytes)[0] > 1 || bytes->size() > 524289 || (!(*bytes)[0] && bytes->size() != 524289) ||
       fragments_.size() + bytes->size() > 32 * 1024 * 1024 + 1)
      return false;
    fragments_.append(bytes->data() + 1, bytes->size() - 1);
    if((*bytes)[0] == 0) return true;
    ++last_;
    auto packet = Json::parse(std::exchange(fragments_, {}), nullptr, false);
    return decode(transfer::move(packet));
  }
  LocalDeliveryCode send(std::string op, Json data) const noexcept {
    if(!stream_) return LocalDeliveryCode::wrong_route;
    auto body = Json{{"ticket", ticket_}, {"op", op}, {"data", transfer::move(data)}}.dump();
    if(body.size() > 1048576) return LocalDeliveryCode::frame_limit;
    bool posted = post_({name_, sidecar::Deliver::id, transfer::move(body)}, DeviceDone{[](Reply reply) {
                          if(auto* body = std::get_if<std::string>(&reply); !body || *body != "0")
                            std::fputs("channel delivery admission not confirmed\n", stderr);
                        }});
    return posted ? LocalDeliveryCode::ok : LocalDeliveryCode::busy;
  }
  bool configure(std::string text) {
    auto info = Json::parse(text, nullptr, false);
    if(!info.is_object() || !info.contains("flags") || !info.contains("echo") || !info["echo"].is_boolean() || !info.contains("activity") ||
       !info["activity"].is_boolean() || !info.contains("auth") || !info["auth"].is_string())
      return false;
    if(!info["echo"].get<bool>()) echo_.reset();
    ack_ = info.contains("ingress_ack") && info["ingress_ack"] == true;
    activity_ = info["activity"].get<bool>();
    auth_.assign(info["auth"].get<std::string>());
    auto const* flags = &info["flags"];
    if(!flags->is_array() || flags->size() > queue_flag_order.size() + 1) return false;
    ChannelCapabilities advertised{};
    for(std::size_t i = 0; i < std::min(flags->size(), queue_flag_order.size()); ++i) {
      if(!(*flags)[i].is_boolean()) return false;
      if((*flags)[i].get<bool>()) advertised = advertised | queue_flag_order[i];
    }
    if(auto only = info.find("current_turn_final_only"); only != info.end()) {
      if(!only->is_boolean()) return false;
      if(only->get<bool>()) advertised = advertised | ChannelCapabilities::current_turn_final_only;
    }
    if(!valid_queue_capabilities(advertised)) return false;
    if(info.contains("selection_ack") && !info["selection_ack"].is_boolean()) return false;
    if(info.contains("selection_ack") && info["selection_ack"] == true) {
      if(!supports(advertised, ChannelCapabilities::interaction)) return false;
      advertised = advertised | ChannelCapabilities::selection_ack;
    }
    if(flags->size() == queue_flag_order.size() + 1) {
      auto const* d = &flags->back();
      if(!supports(advertised, ChannelCapabilities::task_notice) || !d->is_array() || d->size() != 2 || !(*d)[0].is_string() || !(*d)[1].is_string())
        return false;
      auto scope = (*d)[0].get<std::string>(), target = (*d)[1].get<std::string>();
      if(scope.empty() || target.empty() || scope.size() > 65536 || target.size() > 65536 || scope.find('\0') != scope.npos || target.find('\0') != target.npos)
        return false;
      opened_.task_default.emplace(HumanRouteFacts{transfer::move(target), transfer::move(scope)});
    }
    if(activity_ && !echo_) return false;
    opened_.capabilities = advertised;
    return true;
  }

public:
  Queue(DevicePost post, LanguageRuntimeOptions runtime, std::string ticket, channel::CommandMenu menu, ChannelGeneration gen, ChannelRecovery* recovery)
      : recovery_(recovery), post_(transfer::move(post)), runtime_(transfer::move(runtime)), ticket_(transfer::move(ticket)),
        generation_(transfer::move(gen).first_ticket), name_(key(&generation_)), menu_(transfer::move(menu)) {}
  ~Queue() {
    if(attempted_ && !close()) std::fputs("physical queue release failed\n", stderr);
  }
  bool prepared_{};
  bool open(std::string, channel::ExternalChannelDeclaration) noexcept { return std::exchange(prepared_, false); }
  bool prepare_open(uv_loop_t* loop, std::string root, channel::ExternalChannelDeclaration endpoint, OpeningDone done) noexcept {
    if(attempted_ || !ticket_.starts_with("physical-")) return false;
    auto end = ticket_.data() + ticket_.size();
    auto rc = std::from_chars(ticket_.data() + 9, end, link_);
    if(rc.ec != std::errc{} || rc.ptr != end || !link_) return false;
    auto row = record(&root, &endpoint);
    if(!row) return false;
    auto launch = channel_launch(root, runtime_, endpoint.provider, endpoint.version);
    if(auto* error = std::get_if<std::string>(&launch)) {
      stdio::line(stderr, {"physical channel launch: ", error->c_str()});
      return false;
    }
    auto stream = transport::open_pair(), echo = transport::open_pair(SOCK_DGRAM);
    if(std::holds_alternative<int>(stream) || std::holds_alternative<int>(echo)) return false;
    auto incoming = std::get<transport::Pair>(transfer::move(stream)), signals = std::get<transport::Pair>(transfer::move(echo));
    Json request = {{"op", "open"},
                    {"endpoint", endpoint.endpoint},
                    {"kind", endpoint.kind},
                    {"version", endpoint.version},
                    {"generation", generation_},
                    {"ticket", ticket_},
                    {"link", link_},
                    {"menu", entries(&menu_)},
                    {"record", std::exchange(row->row, {})},
                    {"bindings", std::exchange(row->bindings, {})}};
    endpoint_.assign(endpoint.endpoint);
    wire_json::put(&request, "ingress_ack", true);
    wire_json::put(&request, "selection_ack", true);
    auto cursor = recovery_->admitted.find(endpoint_);
    if(cursor != recovery_->admitted.end()) wire_json::put(&request, "admitted_cursor", cursor->second);
    auto prior = recovery_->inbox.find(endpoint_);
    if(prior != recovery_->inbox.end()) {
      auto routes = Json::array();
      for(auto i = prior->second.messages.begin(); i != prior->second.messages.end(); ++i) {
        auto target = prior->second.targets.find(i->request);
        if(target == prior->second.targets.end()) return false;
        routes.push_back(Json::array({i->actor, i->request, i->route_token, target->second.second}));
        restored_ = i->route_token;
      }
      wire_json::put(&request, "resume_inputs", transfer::move(routes));
    }
    attempted_ = true;
    stream_.reset(incoming.host.take());
    echo_.reset(signals.host.take());
    return LoopReply::send(
        loop, &post_,
        {name_, sidecar::Configure::id, request.dump(), std::get<Declaration>(transfer::move(launch)), incoming.child.take(), signals.child.take(), link_},
        ff_static::bind_once(
            [loop, pause = !endpoint.accepts](auto access, auto finish, Reply result) {
              auto ok = access->opened(transfer::move(result));
              if(ok && pause)
                return access->request_fence(
                    loop, true,
                    FenceDone{ff_static::bind_once([](auto finish, IngressFence receipt) { finish(receipt == IngressFence::ready); }, transfer::move(finish))});
              finish(ok);
            },
            lease::access::make_rw(*this), transfer::move(done)));
  }
  bool opened(Reply result) noexcept {
    auto prior = recovery_->inbox.find(endpoint_);
    // A rejected open still owns an attempted ticket. Close it normally and
    // allow earlier mounts in this generation to drain before rollback.
    if(std::holds_alternative<Declined>(result)) return false;
    auto* body = std::get_if<std::string>(&result);
    if(!body) {
      isolate(nullptr);
      return false;
    }
    if(!configure(std::exchange(*body, {}))) return false;
    if(prior != recovery_->inbox.end()) {
      if(!ack_) return false;
      auto* messages = &prior->second.messages;
      while(!messages->empty()) {
        arrivals_.push_back(std::exchange(messages->front(), {}));
        messages->pop_front();
      }
      targets_.merge(prior->second.targets);
      recovery_->inbox.erase(prior);
    }
    prepared_ = true;
    return true;
  }
  bool accept_input(QueuedHumanInput const* input) noexcept {
    if(!ack_ && !(input->interaction && supports(opened_.capabilities, ChannelCapabilities::selection_ack))) return true;
    if(input->route_token <= restored_) return true;
    if(!cursor_.empty()) recovery_->admitted[endpoint_].assign(std::exchange(cursor_, {}));
    return send("ingress_ack", Json::array({input->request, input->route_token})) == LocalDeliveryCode::ok;
  }
  void isolate(std::deque<QueuedHumanInput>* inputs) noexcept {
    if(ack_ && inputs && !inputs->empty()) {
      auto* retained = &recovery_->inbox[endpoint_];
      while(!inputs->empty()) {
        retained->messages.push_back(std::exchange(inputs->front(), {}));
        inputs->pop_front();
      }
      for(auto i = retained->messages.begin(); i != retained->messages.end(); ++i) {
        auto target = targets_.extract(i->request);
        if(target) retained->targets.insert(transfer::move(target));
      }
    }
    if(recovery_->isolated.insert(generation_).second && !post_({name_, 0, "isolate"}, DeviceDone{[](Reply result) {
                                                                  if(!std::holds_alternative<std::string>(result))
                                                                    std::fputs("channel isolation not confirmed\n", stderr);
                                                                }}))
      std::fputs("channel isolation submission failed\n", stderr);
    stream_.reset();
    echo_.reset();
  }
  bool framed_ingress() const noexcept { return true; }
  bool receive_ready() noexcept {
    if(!stream_) return false;
    for(unsigned i = 0; i < 64; ++i) {
      auto n = ::read(*stream_, packet_.data() + used_, packet_.size() - used_);
      if(n < 0) return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
      if(!n) return false;
      used_ += static_cast<size_t>(n);
      if(used_ < packet_.size()) continue;
      if(used_ == sidecar::rpc::header_size) {
        auto size = std::uint32_t(packet_[20]) | (std::uint32_t(packet_[21]) << 8) | (std::uint32_t(packet_[22]) << 16) | (std::uint32_t(packet_[23]) << 24);
        if(!size || size > 1048704) return false;
        packet_.resize(used_ + size);
      } else {
        if(!consume()) return false;
        packet_.resize(sidecar::rpc::header_size);
        used_ = 0;
      }
    }
    return true;
  }
  std::string auth_fields() noexcept { return auth_; }
  ChannelCapabilities capabilities() const noexcept { return opened_.capabilities; }
  bool tool_activity() const noexcept { return activity_; }
  int echo_fd() const noexcept { return echo_ ? *echo_ : -1; }
  int wake_fd() noexcept { return stream_ ? *stream_ : -1; }
  std::optional<HumanRouteFacts> task_default() const noexcept { return opened_.task_default; }
  void request_fence(uv_loop_t* loop, bool pause, FenceDone done) noexcept {
    if(!stream_) return done(IngressFence::failed);
    if(pause && (!targets_.empty() || !arrivals_.empty() || !receipts_.empty() || used_ || !fragments_.empty())) return done(IngressFence::busy);
    LoopReply::send(loop, &post_, {name_, sidecar::Configure::id, Json{{"op", "fence"}, {"ticket", ticket_}, {"pause", pause}}.dump()},
                    ff_static::bind_once(
                        [](auto finish, Reply receipt) {
                          auto* body = std::get_if<std::string>(&receipt);
                          finish(!body ? IngressFence::failed : *body == "0" ? IngressFence::ready : *body == "1" ? IngressFence::busy : IngressFence::failed);
                        },
                        transfer::move(done)));
  }
  void request_close(uv_loop_t* loop, OpeningDone done) noexcept {
    if(!std::exchange(attempted_, false) || recovery_->isolated.contains(generation_)) return done(true);
    LoopReply::send(loop, &post_, {name_, sidecar::Configure::id, Json{{"op", "close"}, {"ticket", ticket_}}.dump()},
                    ff_static::bind_once(
                        [this](auto finish, Reply receipt) {
                          stream_.reset();
                          echo_.reset();
                          auto* body = std::get_if<std::string>(&receipt);
                          finish(body && *body == "0");
                        },
                        transfer::move(done)));
  }
  IngressFence fence(bool pause) noexcept {
    if(!stream_) return IngressFence::failed;
    if(pause && (!targets_.empty() || !arrivals_.empty() || !receipts_.empty() || used_ || !fragments_.empty())) return IngressFence::busy;
    auto value = lifecycle_request(&post_, {name_, sidecar::Configure::id, Json{{"op", "fence"}, {"ticket", ticket_}, {"pause", pause}}.dump()});
    return !value ? IngressFence::failed : *value == "0" ? IngressFence::ready : *value == "1" ? IngressFence::busy : IngressFence::failed;
  }
  QueuedHumanIngress take_input() noexcept {
    if(arrivals_.empty()) return QueueRead::empty;
    auto value = std::exchange(arrivals_.front(), {});
    arrivals_.pop_front();
    return value;
  }
  QueuedHumanDelivery take_receipt() noexcept {
    if(receipts_.empty()) return QueueRead::empty;
    auto value = receipts_.front();
    receipts_.pop_front();
    return value;
  }
  QueueRouteSnapshot route_snapshot(QueueRouteKey query) noexcept {
    auto p = targets_.find(query.request);
    if(p == targets_.end() || p->second.first != query.token) return {};
    if(query.remember && send("remember", Json::array({query.request, query.token, true})) != LocalDeliveryCode::ok) return {};
    return {p->second.second};
  }
  LocalDeliveryCode submit(QueuedHumanPresentation value) noexcept {
    Json frames = Json::array();
    for(auto item : transfer::Drain{std::exchange(value.frames, {})}) frames.push_back(frame(transfer::move(item)));
    auto result = send("present", Json::array({value.ticket, value.request, value.route_token, transfer::move(frames), value.extent,
                                               value.kind == LocalDeliveryKind::terminal ? "terminal" : "preview"}));
    if(value.kind == LocalDeliveryKind::terminal && result == LocalDeliveryCode::ok) targets_.erase(value.request);
    return result;
  }
  LocalDeliveryCode submit_task_notice(QueuedTaskNotice v) noexcept {
    return send("task", Json::array({v.ticket, v.scope, v.reply_target, v.delivery_id, content(std::exchange(v.content, {}))}));
  }
  LocalDeliveryCode submit_cache_notice(QueuedCacheNotice v) noexcept {
    return send("cache", Json::array({v.ticket, v.request, v.reply_target, projection(std::exchange(v.projection, {}))}));
  }
  LocalDeliveryCode submit_sleep_notice(QueuedSleepNotice v) noexcept { return send("sleep", Json::array({v.ticket, v.request, v.reply_target})); }
  bool close() noexcept {
    if(!std::exchange(attempted_, false)) return true;
    if(recovery_->isolated.contains(generation_)) return true;
    auto value = lifecycle_request(&post_, {name_, sidecar::Configure::id, Json{{"op", "close"}, {"ticket", ticket_}}.dump()});
    stream_.reset();
    echo_.reset();
    return value && *value == "0";
  }
};
}
port::Owner<HumanQueuePort> channel_port(DevicePost post, LanguageRuntimeOptions runtime, std::string ticket, channel::CommandMenu menu,
                                         ChannelGeneration generation, ChannelRecovery* recovery) noexcept {
  return port::create<HumanQueuePort, Queue>(transfer::move(post), transfer::move(runtime), transfer::move(ticket), transfer::move(menu),
                                             transfer::move(generation), recovery);
}
bool channel_menu(DevicePost post, ChannelGeneration generation, channel::CommandMenu menu) noexcept {
  return post({key(&generation.first_ticket), sidecar::Menu::id, Json{{"generation", generation.first_ticket}, {"menu", entries(&menu)}}.dump()},
              DeviceDone{[](Reply receipt) {
                auto* body = std::get_if<std::string>(&receipt);
                if(!body || *body != "0") std::fputs("channel menu refresh unconfirmed\n", stderr);
              }});
}
void request_release(uv_loop_t* loop, DevicePost post, ChannelGeneration generation, ChannelRecovery* recovery, Released done) noexcept {
  auto name = key(&generation.first_ticket);
  if(recovery->isolated.contains(generation.first_ticket)) {
    LoopReply::send(loop, &post, {name, 0, "fault_join"},
                    ff_static::bind_once(
                        [recovery, token = generation.first_ticket](auto finish, Reply result) {
                          if(!std::holds_alternative<std::string>(result)) return finish(ChannelRelease::failed);
                          recovery->isolated.erase(token);
                          finish(ChannelRelease::released);
                        },
                        transfer::move(done)));
    return;
  }
  LoopReply::send(loop, &post, {name, sidecar::Configure::id, Json{{"op", "release"}, {"generation", generation.first_ticket}}.dump()},
                  ff_static::bind_once(
                      [loop, post, name](auto finish, Reply ack) {
                        auto* body = std::get_if<std::string>(&ack);
                        if(body && *body == "1") return finish(ChannelRelease::busy);
                        LoopReply::send(loop, &post, {name, 0},
                                        ff_static::bind_once(
                                            [ok = body && *body == "0"](auto finish, Reply joined) {
                                              finish(ok && std::holds_alternative<std::string>(joined) ? ChannelRelease::released : ChannelRelease::failed);
                                            },
                                            transfer::move(finish)));
                      },
                      transfer::move(done)));
}
ChannelRelease channel_release(DevicePost post, ChannelGeneration generation) noexcept {
  auto name = key(&generation.first_ticket);
  auto answer = lifecycle_request(&post, {name, sidecar::Configure::id, Json{{"op", "release"}, {"generation", generation.first_ticket}}.dump()});
  if(answer && *answer == "1") return ChannelRelease::busy;
  auto retired = lifecycle_request(&post, {name, 0});
  return answer && *answer == "0" && retired ? ChannelRelease::released : ChannelRelease::failed;
}
}
